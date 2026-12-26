# Borderlands 2 VR (PC, Steam) -> Meta Quest 2 standalone

Source: the user's Steam copy at `C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR`
(never edit it, never write into it). Same idea as fgm/: run the real exe code on the Quest,
game files copied to the headset's storage (like `/sdcard/FamilyGuyBTTM`), only the files the
port needs.

## What the PC build is (checked 2026-12-06)

- `Binaries\Win64\Borderlands2VR.exe` 32.7 MB, **x86-64** (machine 0x8664), Unreal Engine 3
  (Gearbox's "Willow"), MSVC 2010 (`MSVCR100`/`MSVCP100`). Not packed, no Denuvo, no Steam
  stub section (.text 21.7 MB, .rdata 7.8 MB, .data 2.0 MB, .pdata 1.16 MB).
  `.pdata` lists every function's start/end and unwind info: function bounds come for free,
  unlike FGUY.exe.
- Imports (full list: `imports.txt`): KERNEL32 136, MSVCR100 162, USER32 84, GDI32 28,
  steam_api64 20, WININET/WINHTTP (SHiFT / news, can fail), d3d9 (only Direct3DCreate9 + PERF),
  D3DCOMPILER_43 (D3DCompile/Reflect/Preprocess), d3dx9/d3dx11 (only checks/compile),
  X3DAudio/XAPOFX (XAudio2 is COM, created at run time), DINPUT8, nvtt_64 (texture compressor,
  editor only), PhysX 2.8 64-bit (`PhysXLoader64`, `PhysXExtensions64`, Apex*), bink2w64.
  `d3d11.dll`/`dxgi.dll` are loaded at run time (strings only).
  **openvr_api**: only `VR_InitInternal`, `VR_ShutdownInternal`, `VR_GetInitToken`,
  `VR_IsInterfaceVersionValid`; everything else is through the OpenVR C++ interfaces
  (IVRSystem, IVRCompositor, ...) returned by `VR_GetGenericInterface`-style calls.
- 227 imports from `ShippingPC-WillowGame-PCConsole.exe` = the exe's own name at build time:
  Wwise (`AK::SoundEngine` ...) is linked into the exe and exported, then imported back.
  The loader binds those to the exe's own exports.
- Rendering: D3D11, SM5. Precompiled shaders: `WillowGame\CookedPCConsole\RefShaderCache-PC-D3D-SM5.upk`
  (190 MB DXBC) + `GlobalShaderCache-PC-D3D-SM5.bin`. `Engine\Shaders\*.usf` are also there
  (runtime compile only if a shader is missing from the cache).
- Data 10.8 GB: `.tfc` texture caches 3.97 GB, Wwise `.pck` 3.07 GB, `.upk` 2.16 GB, Bink 2
  `.bik` 1.54 GB (259 videos).

## Why it is NOT easier than Family Guy (told to the user 2026-12-06)

Easier: the game already does VR itself (stereo rendering, head tracking, motion controller
aiming, VR menus/HUD, comfort options). The VR layer is just OpenVR -> OpenXR (what
OpenComposite does), no first-person camera/hands work like fgm needed.

Harder:
1. 64-bit guest (fgm's pc2c is 32-bit x86 only): new register model (16 GPRs, RIP-relative,
   SSE/AVX instead of x87), 64-bit guest addresses (image at 0x140000000), Windows x64
   calling convention, table-based (`.pdata`/`.xdata`) exceptions.
2. ~3x the code of FGUY.exe, plus the PhysX 2.8 / APEX / Bink 2 DLLs also have to be
   recompiled (no source, no Android builds; FFmpeg has no Bink 2 decoder).
3. D3D11 SM5 instead of D3D9 (DXBC shaders -> GLSL/SPIR-V with vkd3d-shader).
4. Performance: the PC game's minimum is a GTX 970 / i5-4590 for 90 Hz; the Quest 2 is far
   below that and the recompiled code is slower than native. Expect low render size, lowest
   settings, and 36 fps game rate with the headset's reprojection at 72 Hz (as fgm does).
5. Memory: Quest 2 apps get ~3-4 GB. Texture pool / streaming must be cut via ini overrides
   in our layer (never by editing the user's files).

## Route (same method as fgm, rea-games checks)

1. **Static recompile x86-64 -> C** (Ghidra p-code, like fgm's pc2c.py but a 64-bit Cpu),
   built for Windows x64 (PC test host) and Android arm64. Win32 calls go to shims.
   Same for the PhysX/APEX/Bink 2 DLLs.
2. **PC host first**, checked against the original on PC with rea-games cases (fake clock,
   seeded RNG, input tape, traces).
3. **Graphics**: D3D11 on the Quest. Options to decide by testing: DXVK (D3D11 -> Vulkan,
   needs Vulkan features the Quest 2 driver may lack) or our own D3D11 on GLES 3.2 with
   vkd3d-shader for DXBC (the fgm gl9 approach).
4. **Audio**: Wwise is in the exe; it outputs via XAudio2 -> our XAudio2 shim -> AAudio.
5. **VR**: OpenVR interfaces -> OpenXR (Quest runtime), Touch controllers as the game's
   Vive/Oculus Touch input. OpenComposite is the reference for the mapping.
6. **Files**: `required-files.txt` + exe SHA-256 check, `tools\copy-game-files.ps1` to
   `/sdcard/Borderlands2VR` (folder layout kept: Binaries, Engine, WillowGame, DLC).
   Saves/ini changes go to the app's own storage, never into the copied game files.

## Work folders

- `bl2vr\` (this folder): notes, tools, translator, host.
- `E:\bl2vr\`: big outputs (Ghidra project, p-code, generated C, builds).

## Status

- 2026-12-06: inventory done (`imports.txt`). Ghidra project `E:\bl2vr\ghidra` (project BL2VR)
  import + auto-analysis: 594 s (`tools\analyze.ps1`; it imports a copy at
  `E:\bl2vr\in\Borderlands2VR.exe` because analyzeHeadless.bat breaks on "(x86)" in the path).
  fgm's ExportFuncs.java works unchanged on x64: `E:\bl2vr\funcs.tsv` 116,571 functions
  (FGUY.exe: 33,096), 90,422 indirect-target entries, 1,854 unresolved jumps (switch tables
  to recover). `.pdata` has 96,652 entries (leaf functions have none); compare the two sets
  before translating.
- 2026-12-06: ExportPcode: `E:\bl2vr\pcode\pcode.txt` 790 MB, 4.97 M instructions, 21.2 M p-code
  ops. `tools\pcstats.py` counts what is used (`E:\bl2vr\pcstats.txt`): every opcode is one
  fgm's pc2c already handles; userops are a few SSE ops + LOCK (1,268 locked instructions:
  unlike FGUY.exe this exe has real atomics, still done with fgm's one global lock) + INT3 +
  CPUID. No AVX (no 32-byte register use), no x87, GS/FS never read (TLS via TlsGetValue).
  Ghidra writes 32-bit register results with an explicit `INT_ZEXT r:0:8 r:0:4`, so the
  x64 upper-half clearing needs no special case.

## Translator (x86-64 -> C)

- `tools\pc2c64.py` = copy of fgm's pc2c.py with: 64-bit address literals (`0x..ULL`),
  RAX..R15 promoted as 8-byte locals (`GReg.q/.d/.w/.b`), no x87 slots, 128-bit
  INT_ADD/SUB/MULT and INT_SEXT to 16 (MUL/IMUL r64 -> RDX:RAX).
- `rt\cpu.h` = fgm's with: `Cpu.r[0x1600]` (XMM0..15), **guest address == host address**
  (`MEM(a)` is a cast; the image goes at its own base 0x140000000; heap/stacks/shim memory
  are ordinary host memory), 64-bit FnEnt/call_ind/jmp_ind/TR, RETCHK on RIP (0x288), and
  co_movmskpd/sqrtps/divps/pshufhw/pshuflw.
- Test: first 250 functions translate with 0 unsupported ops and compile with llvm-mingw
  (x86_64) and the NDK r30 clang (aarch64-linux-android30). Full run: `E:\bl2vr\gen`, log
  `E:\bl2vr\gen.log`.
- Full run: 116,571 functions, 467 files, 14.5 M C statements, 0 unsupported ops (added
  128-bit compare/shift/div). All of it compiles for x64 (`tools\build-gen.ps1`, build dir
  `E:\bl2vr\build-x64`). arm64: only the 250-function sample compiled so far.
- CPUID: Ghidra's p-code passes an 8-byte result pointer, so `rt_cpuid` returns uint64_t.
- GS: only gs:[0x30] (TEB self, CRT startup) and gs:[0x10] (stack probe) are read. Each Cpu
  gets a fake TEB (StackBase +8, StackLimit +0x10, Self +0x30) and GS_OFFSET (r 0x118) points
  at it.
- `tools\regen.ps1 [-Scripts X.java]` = run project-changing Ghidra scripts, re-export,
  re-translate (bl2vr scripts in `tools\ghidra`, fgm's export scripts reused).
- `tools\ghidra\RecoverFuncs64.java`: adds every non-chained `.pdata` start and every aligned
  8-byte data pointer into .text (static initializer tables, vtables) as a function. Needed
  because _initterm called 0x141439a10, a static initializer Ghidra had not found.

## PC host (`host\`, `tools\build-pc.ps1` -> `E:\bl2vr\build-x64\bl2vr.exe`)

- Run: `bl2vr.exe [--trace-imports] "<game folder>"`. Loads the exe at 0x140000000 (identity
  mapping), binds imports to shims or numbered stubs at 0x7ff000000000 (a call to an
  unimplemented one stops with its name), runs the entry on a guest Cpu.
- Linked `-static` (otherwise exit 0xC0000135, missing llvm-mingw DLLs).
- Shims done: all 162 MSVCR100 + 4 MSVCP100 imports (`shims_crt.c`), all 136 KERNEL32
  (`shims_kernel.c`). Win64 conventions in `host.h` (ARG/RET/shim_va). Files: reads from the
  game folder, writes only under `%LOCALAPPDATA%\bl2vr-port` (`host_check_write` refuses the
  game folder; Android: `<game>/User`).
- The 227 "ShippingPC-WillowGame-PCConsole.exe" entries in `imports.txt` are the exe's own
  exports (Wwise, statically linked), not imports: nothing to bind.
- More shims: `shims_user.c` (USER32 + IMM32: window table, message queue, x64 MSG/CREATESTRUCT),
  `shims_misc.c` (GDI32, ADVAPI32 empty registry, ole32 with no COM classes, SHELL32, WINMM,
  PSAPI), `shims_ext.c` (tbbmalloc real; Steam/network/DirectInput/gdiplus/bink/d3d9/D3DCompile
  answer "not available"; VR_InitInternal fails with HmdNotFound until the OpenXR layer exists).
- LoadLibrary returns fake modules (GetProcAddress gives named stubs); refused: cudart,
  PhysXCooking, nvtt, fbxsdk, EasyHook, dbghelp, APEX, faultrep, PhysXDevice.
- 600 imports, 298 still without shim: USER32, GDI32, ADVAPI32, ole32/OLEAUT32, SHELL32,
  steam_api64, WININET/WINHTTP, d3d9/D3DCOMPILER_43/d3dx, X3DAudio/XAPOFX, DINPUT8, WINMM,
  IMM32, PSAPI, gdiplus, bink2w64, openvr_api, PhysX, tbbmalloc, ApexFramework.
- 2026-12-06: CRT startup runs through the shims until _initterm calls an untranslated static
  initializer (fixed by RecoverFuncs64, see above).
- RecoverFuncs64 pass 3: addresses taken in code (`lea rsi,[f]`, e.g. the constructor handed to
  the vector constructor iterator) that land outside every function: +757. Totals: pdata +2,
  data pointers +7,806, code refs +757 -> 125,137 functions.
- Writes into the game folder (Temp\UCDebugger, logs, caches) are redirected to
  `<user folder>\Game\<same path>` (`host_write_path`); `host_path` reads that overlay first, so
  the copied game files are never changed. A game file opened for update is copied over first.
  Find*W does not merge the overlay yet.
- Steam: `shims_steam.c` is an offline stand-in (no Steam on Quest; with SteamAPI_Init failing the
  game shows "Steam must be running" and quits). Interfaces are host objects whose vtable slots
  are stubs; a slot with no code stops with "ISteamX!slot N". Versions from steam_api64.dll:
  SteamUser016, SteamFriends013, SteamUtils005, Apps005, RemoteStorage008, UserStats011.
- Ordinal imports: WSOCK32 (WSAStartup works, sockets fail with WSAENETDOWN), XINPUT1_3 #2/#3
  (no pad yet), OLEAUT32 #2/#6 (BSTR). nvtt: no-op objects, process() fails.
- **Native DLLs on the PC host** (`native.c`): guest address == host address, so the game uses the
  real Windows dxgi.dll/d3d11.dll. A guest call into a native DLL's code goes through one generic
  thunk (loads RCX/RDX/R8/R9 and XMM0-3, copies 16 stack slots, returns RAX/XMM0): no
  per-method wrappers. The PC build renders with real D3D11 (translation bugs and graphics bugs
  stay apart). Quest: our own D3D11 layer (DXVK-native or GLES) + per-method signature table
  for the ARM64 convention. Native code must not call back into guest code (fine for D3D11).
- **Game DLLs translated** (`tools\dlls.ps1`, `dll-bases.txt`, `host\dlls.c`): PhysX 2.8
  (Loader, Core, Cooking, Extensions, NxCharacter) and APEX (Framework, Clothing(+Legacy),
  Destructible(+Legacy)). All prefer 0x180000000: each is rebased in Ghidra to its own 16 MB
  slot from 0x1A0000000, the loader maps the user's DLL there and applies its relocations, binds
  imports (imports between translated DLLs go straight to exports) and runs the translated
  DllMain. They link the CRT statically and import only KERNEL32 (+ a few USER32/ADVAPI32/
  IPHLPAPI). Per-DLL output `E:\bl2vr\dll\<name>\`, table `gt_<name>`. PhysXCore64: 5,112
  functions, 1.75 M C statements.
- **Ghidra's rebase does not relocate data**: after Rebase.java the addresses move but 8-byte
  pointers in .rdata/.data still read 0x180xxxxxx, so Ghidra found no vtable/initializer
  functions in the DLLs. RecoverFuncs64 takes the preferred base as 2nd argument and shifts such
  values; pc2c64 `--reloc <dll> <newbase>` (now DIR64) shifts relocated imm64 constants in code.
  The loader relocates the data at run time, so generated code reads correct pointers.
- 2026-12-06 run: all PhysX/APEX DLLs load translated and their DllMain runs; PhysXLoader finds
  the bundled PhysXCore (PhysXUpdateLoader64 and AgPerfMon refused, registry empty). The engine
  creates its window (LaunchUnrealUWindowsClient), starts RenderingThread and the splash window.
  XAudio2 2.7 CoCreateInstance fails for now (no sound yet).
- RecoverFuncs64 pass 3 also catches C++ catch continuations (the catch funclet returns them
  with `lea rax,[...]`) and splits their parent function: a `jmp` in the parent then lands
  mid-function. Fixed by running fgm's FixCallTargets.java afterwards (every jump that leaves its
  function lands on an entry); `regen.ps1 -Scripts FixCallTargets.java`, and dlls.ps1 runs it.
- The DLLs' static CRTs needed ~60 more KERNEL32 functions (Fls*, SList, private heaps, locale/
  code page, *A variants): added to `shims_kernel.c`.
- Run with `BL2VR_ARGS="-log -forcelogflush"`: UE3 writes `Launch.log` under the user folder
  (`%LOCALAPPDATA%\bl2vr-port\Borderlands 2 VR\WillowGame\Logs`). `BL2VR_LOG_FILES=1` logs every
  file open. Packages are LZO-compressed: `tools\upkunpack.py in.upk out.upk` unpacks the fully
  compressed ones (those with a `.uncompressed_size` file) for searching.

- `tools\ghidra\ResolveSwitches64.java` (after RecoverFuncs64, before FixCallTargets; dlls.ps1
  and `regen.ps1 -Scripts RecoverFuncs64.java,ResolveSwitches64.java,FixCallTargets.java`)
  resolves MSVC x64 jump tables Ghidra left unresolved (`lea r,[imagebase]; mov e?x,[r+idx*4+tab];
  add; jmp`). A 74-case one in PhysXCore (allocator wrapper) sent the game to untranslated code.
  RecoverFuncs64 also accepts a function start after a raw indirect `jmp` (runs of tiny thunks
  that only data points at). Report: `switches.txt` next to `recover.txt`.
- `tools\run-pc.ps1 [-Native]`: one run, prints the stop reason and the Launch.log tail.
- DirectInput 8 (`shims_dinput.c`): system mouse + keyboard devices fed by the platform layer.
- Steam stand-in: callbacks (SteamAPI_RegisterCallback / RunCallbacks) work; user stats and
  achievements in memory (RequestCurrentStats posts UserStatsReceived_t); Steam Cloud off;
  friends/screenshots/P2P networking answer "nothing".

### `--native`: reference run of the ORIGINAL code (PC only)
`bl2vr.exe --native <game>` runs the real exe and the game DLLs natively (x64 on x64) with the
same loader, shims, overlay and Steam stand-in. Import stubs become `call [G_IMPORT-8]` slots
into `native_import_entry` (native.c), which hands the registers to the same shim code; host
calls into game code (`cpu_call`) run natively on the Cpu's big guest stack. Same files and same
shims, so **any behaviour difference between a normal and a `--native` run is a translation
bug**; when both fail the same way the cause is the shims. First use: the font error below
happened in both runs.

### C++ exceptions (`host\eh.c`)
UE3's `appThrowf` throws the message (TCHAR*) and the game catches it (e.g. StaticLoadObject:
"Failed to find object 'Font WillowEngineFonts.MediumFont'" is caught, warned and the engine
goes on). eh.c does MSVC x64 EH on the guest stack: virtual unwind with the images' .pdata
unwind codes, __CxxFrameHandler3 FuncInfo (ip->state map, unwind map, try blocks), type match
by TypeDescriptor name, destructors (unwind funclets) on the way, catch funclet called with the
establisher frame, then resume. Resuming in translated code: `RETCHK` after every call is now
always on; with `c->unw_active` set every generated function returns at its next call site until
the one whose return address is the catching frame's, which `jmp_ind`s to the continuation
(`rt_retmiss`, rt.c). `--native` jumps there directly. Not done yet: rethrow (`throw;`), throws
crossing a host callback, SEH `__try` frames. `BL2VR_LOG_EH=1` logs each throw.

### OpenVR stand-in, shots, scripted input
- `shims_openvr.c`: `openvr_api.dll` is a fake module; IVRSystem_012 / IVRCompositor_016 and the
  other SDK 1.0.2 interfaces read and write `g_vr` (render size, FOV tangents, IPD, Hz, head and
  hand poses, buttons/axes). The Quest OpenXR layer will fill `g_vr`; on PC it is a still headset.
  WaitGetPoses paces to `g_vr.hz`. Both eyes are submitted from ONE 2880x1584 texture (side by
  side, bounds per eye), R10G10B10A2 (format 28).
- `vrshot.c`: `BL2VR_SHOT_FRAMES=60,300` (run-pc.ps1 `-Shots`) writes
  `E:\bl2vr\shots\frame_<n>_<left|right>.png` from the submitted texture.
- `BL2VR_INPUT="frame:hand:button[:frames],..."` (hand l|r; button trigger|grip|menu|a|pad|system
  or a bit number; held 8 frames by default): sets the controller state and queues
  VREvent_ButtonPress/Unpress for PollNextEvent(WithPose).
- `BL2VR_DUMP_AFTER=<s>`: dump every guest thread's stack after s seconds and exit (stalls).
- User32 message queues are per thread (window -> creating thread), like Win32; one shared queue
  left the splash thread waiting forever. WNDCLASSW's lpszClassName is at +64 on x64 (not +56).

### Milestones
- 2026-12-06: translated PC build renders the title screen ("Press trigger") and, after a scripted
  trigger press at frame 400, the 3D MAIN MENU (Sanctuary cliff, Axton, NEW GAME/OPTIONS/...)
  in stereo. ~13 fps on the PC host under the recompiler (frames from ~20 s after start).
  Run: `$env:BL2VR_INPUT='400:r:trigger:10'; .\bl2vr\tools\run-pc.ps1 -Seconds 150 -Shots '380,1500'`
- Next: NEW GAME into a level (watch BinkOpen refused = intro movies skipped; audio stand-ins:
  XAudio2/MMDevice CoCreateInstance still fails), then the Quest build (a64, D3D11 layer, OpenXR).

### The user's Quest 2 (checked over adb 2026-12-06)
- serial 1WMHH834QV1115, Android 14 (UP1A), RAM 5.7 GB, /sdcard 53 GB with 21 GB free.
- Game data copy: `tools\push-quest.ps1` -> `/sdcard/Borderlands2VR/{Engine,WillowGame,DLC}`
  (10.8 GB; DLC is 6 GB of it). Log `E:\bl2vr\push-quest.log`.
- GPU: Adreno 650, Vulkan 1.1.295 (`E:\bl2vr\quest-vkjson.json` from `adb shell cmd gpu vkjson`).
  Has BC texture compression, geometry + tessellation shaders, dualSrcBlend, depthClamp,
  transform_feedback, robustness2, descriptor_indexing, timeline semaphores, synchronization2,
  extended_dynamic_state 1/2, multiview. No logicOp. Not Vulkan 1.3 -> DXVK 2.x is out;
  **route: DXVK 1.10.3 (d3d11 -> Vulkan 1.1) built for Android arm64**, UE3's DXT textures stay
  BC (no transcoding), SM5 bytecode handled by DXVK's DXBC compiler.

### Menu input (2026-12-06, traced with --native breakpoints)
- Main menu ignores the VR controller in BOTH modes, so it is not a translation bug. The pad works:
  `BL2VR_PAD="frame:button[:frames],..."` (a b x y start back up down left right; frames are
  OpenVR frames) scripts XInputGetState for user 0. Down/up move the cursor, A opens EXTRAS etc.
- Why the trigger does nothing: the SteamVR controller reader (0x140abea40) sends every key with
  input-device type 5 (hard-coded `mov byte [rsp+0x30],5`). The movie key handler 0x140c1a100
  turns key FName [0x141dc5d88] into [0x141dc5978] (A/Enter) only when PlayerInput+0x150 == 3
  (vtable+0x308 = 0x14082fad0). With 5, the trigger goes through the movie's key table (+0x188)
  as a GFx MOUSE button at the UI manager's mouse position (+0x210/+0x214), which stays 0,0:
  nothing in the frontend writes it (hardware write-watch, controller sweep and head sweep).
  Open question: what gives the real PC game a menu cursor (laser? Windows mouse?). Until then
  PC tests drive menus with BL2VR_PAD.
- PlayerInput+0x150 setter 0x140f79b10 (called from 0x140c23690 with the key's device type).
- Tools: `BL2VR_AIM=x,y` (right controller at the head, pointing along view tangents),
  `BL2VR_AIM_SWEEP=frame,step` (9x7 grid), `BL2VR_AIM_HEAD=1` (head follows), `BL2VR_HMD=vive`.
  Native breakpoints: `BL2VR_BP=addr,...` `BL2VR_BP_MAX=n` `BL2VR_BP_VT=off` (print [[rcx]+off])
  `BL2VR_BP_DEREF=reg[+off]` `BL2VR_BP_WATCH=1` (hardware write-watch on that address, logs
  `WATCH frame N write at rip`). run-pc.ps1 `-GameArgs`. Env vars do not survive between
  PowerShell tool calls: set them in the same command as run-pc.ps1.
- appError text: the RaiseException shim prints `appError: <message>` (finds Logf's frame by its
  return address 0x1400caf80).

### NEW GAME and movies
- NEW GAME (pad A) opens MegaIntro.bik; a refused BinkOpen there is fatal
  ("I/O failure operating on ..\..\WillowGame\Movies\MegaIntro.bik", from 0x1401f72a7).
  A fake 64x64 one-frame BINK crashes the player (0x140c7bcbe, null texture). So bink2w64.dll
  is now translated like PhysX (dll-bases.txt slot 0x1aa000000) to play the real movies.

## Intro movie plays (2026-12-06, translated build)
- NEW GAME -> MegaIntro.bik plays through translated bink2w64 (silent: DSOUND refused).
- Fixed on the way:
  - pc2c64 `dirty_flow`: a CALL inside an instruction with its own p-code branches (CPUID's
    per-leaf calls) no longer clears the dirty set, so every branch's call stores the cached
    registers first. Before, CPUID leaf 1 reloaded a stale RSI and Bink's CPU table was written
    into the movie player's FArray (scalable_aligned_realloc on 0x30201). All modules regenerated.
  - GetModuleHandleA/W("kernel32") -> fixed handle K32_HANDLE; GetProcAddress on it gives only
    shimmed functions (import_stub_if_shim), 0 otherwise. Bink calls address 1 if
    IsDebuggerPresent cannot be found.
  - TlsFree/FlsFree now clear the slot for every thread (generation counter, as Windows does).
    PhysX freed profiler zones and reused the TLS index; the main thread got the freed object back.
- Debug tools added: BL2VR_TRACE_FROM=lo-hi (imports called from a range, args + result),
  BL2VR_WATCH=addr[,addr] (needs BL2VR_WATCH_GEN=<module> at build), BL2VR_HWATCH_RBP/RSI=off,
  BL2VR_WATCH_VEC=off (report hits where [RCX+off] begin/end is junk), BL2VR_NO_DLL=name
  (use the host stand-in instead of a translated DLL). HOST CRASH lines now give the bl2vr.exe
  offset (nm -n on build-x64\bl2vr.exe maps it).
- Live mirror window "Borderlands 2 VR port - left eye (test mirror)" (vrshot.c) on every PC run;
  BL2VR_MIRROR=0 turns it off. build-pc links gdi32 for it.
- Next: let the movie finish or skip it, and reach the level (frame 6000 still in the movie at 420 s).

## Quest APK, stage 1 (2026-12-07)
- `tools\build-quest.ps1` -> `E:\bl2vr\build-a64\bl2vr-quest.apk` (package com.bl2vrport.borderlands2vr,
  NativeActivity, lib `libbl2vr.so` = all translated modules + host, NDK r30 clang, -O2).
  Based on fgm's build-quest.ps1. `$env:BL2VR_JOBS=N` limits parallel compiles (build-gen.ps1).
- `host\android_main.c`: game thread (64 MB stack) runs main() with `/sdcard/Borderlands2VR`;
  log to logcat tag `bl2vr` + `<app files>/log.txt`; `<app files>/env.txt` KEY=VALUE test settings.
- Headset needs Binaries\Win64 too (exe + DLL images): `push-quest.ps1` now pushes Binaries first.
- File access: `adb shell appops set com.bl2vrport.borderlands2vr MANAGE_EXTERNAL_STORAGE allow`.
- Stage 1 has no picture: d3d11/dxgi are fake modules on Android, so the run stops where the
  game creates its D3D11 device. Next: DXVK 1.10.3 for arm64 as d3d11/dxgi, then OpenXR into g_vr.
- First headset runs (2026-12-07): the translated exe + DLLs run on the Quest 2 through startup,
  configs, Steam stand-in, up to `dxgi.dll!CreateDXGIFactory1` (the planned stop). Fixes on the way:
  `android:allowNativeHeapPointerTagging="false"` (malloc pointers had a b4.. tag byte the x64 code
  breaks on); Android user folder = `<app files>/User` (BL2VR_USER_DIR from android_main; the old
  `<game>/User` sat inside the game folder); the `Gearbox` folder (GearboxEngine.ini) must be pushed.
  Debug on the headset: `env.txt` with `BL2VR_LOG_FILES=1`.

## Quest stage 2: DXVK for d3d11/dxgi (2026-12-07)
- DXVK = dxvk-native 1.9.2 (github misyltoad/dxvk-native master zip, E:\bl2vr\src\dxvk-native-master)
  built by `tools\build-dxvk.ps1` (Meson 1.5.2 from source + msys2 python/glslang, NDK clang
  aarch64-linux-android29, -static-libstdc++) -> `E:\bl2vr\dxvk-a64\src\{d3d11,dxgi}\libdxvk_*.so`.
  Our files copied into the tree: `dxvk\wsi_headless.cpp` (one fake 1832x1920 monitor; the
  swapchain surface is the NativeActivity window, pointer passed as env `BL2VR_ANW` by
  android_main), `dxvk\dxvk_headless_exts.cpp`, `dxvk\util_x86_neon.h` (SSE intrinsics -> NEON).
  build-quest.ps1 puts both .so files in the APK. DXVK logs/state cache: `<app files>`.
- `host\native_android.c` = the bridge (the PC's native.c calls real DLLs; same idea):
  LoadLibrary(dxgi/d3d11) -> dlopen, GetProcAddress -> dlsym (fixed export signatures), and a
  guest call into DXVK code (code ranges from dl_iterate_phdr) moves Win64 args into AAPCS64.
  Per method signature from `host\com_sigs.h` (`tools\gen-comsigs.py` over DXVK's own d3d11/dxgi
  headers: i/f/d per argument). The interface of a vtable: QueryInterface for every known IID,
  deepest one first, first that answers with the same pointer. `BL2VR_NATIVE_LOG=1` logs each.
- First run: CreateDXGIFactory1 and the adapter enumeration work on the Adreno 650 (Vulkan 1.1).
- Then the render thread crashed on a render command with a 0 vtable (FRingBuffer read,
  f_140037930 / f_1402d8f80): x86 store order. The game thread writes the command, then the
  write pointer; arm64 may show the pointer first. Fix: pc2c64 emits `LD%d`/`ST%d` for every
  non-stack load/store (and absolute-address globals); rt/cpu.h makes them ldapr/stlr on arm64
  (misaligned: plain + barrier), plain M on x64. Stack accesses ([RSP..], push/pop/call/ret)
  stay plain. `-march=armv8.2-a+rcpc`. (`BL2VR_ONE_CPU=n` in env.txt pins to one core: the
  app's cpuset is 0-3 at start, 4-6 as top app, so it may not stick.)

## Quest stage 3: OpenXR, Touch controllers, sound (2026-12-07/08)
- VR picture: `host\xr_quest.c` runs OpenXR on DXVK's VkDevice. DXVK's own swapchain draws into an
  AImageReader window nobody sees (android_main sets `BL2VR_ANW` to it), because OpenXR owns the
  app window. The game renders BGRA (VK 44); the Quest has no BGRA swapchain format, so xr_submit
  blits into an RGBA image first.
- Touch controllers: `host\shims_ovr.c` is a LibOVR 1.10 runtime, so the game takes its own Oculus
  path (not the OpenVR/Vive one). The exe's static LibOVR loader is satisfied by an empty
  `<user>\LibOVRRT64_1.dll` (shimutil.c), OpenEventW("OculusHMDConnected") returning a new
  signaled event every call, and WINTRUST/CRYPT32 shims that pass the signature check.
  `BL2VR_OVR=0` goes back to OpenVR. `BL2VR_HAND_PITCH` (degrees, default -40) tips the
  controller pose down: the user said the hands pointed too far up/back at -0.
- Sound: `host\xaudio2.c` = XAudio2 2.7 (CoCreateInstance hook in shims_misc.c) over AAudio.
  Wwise (static in the exe) renders on AK::EventManager and submits 1024-frame float buffers from
  OnVoiceProcessingPassStart. XAudio2 structs are `#pragma pack(1)`: XAUDIO2_BUFFER.pContext is at
  36 and VOICE_STATE.SamplesPlayed at 12. Wrong offsets there = Wwise lost its buffers and only
  a startup sound played. The Quest stops pulling an AAudio stream while the app's 2D window is
  hidden (before the VR session is focused): the mixer reopens the stream when it stalls.
  SetThreadPriority now maps to nice values (Wwise asks for above normal), the mixer runs at
  nice -16, and game thread names go to /proc/self/task/<tid>/comm (top -H shows them).- Movie sound: binkw64 (translated, loaded as bink2w64) plays through the same IXAudio2. It asks
  QueryInterface for IXAudio2 2.8 {60d8dac8}; answering yes made it call the 2.8 vtable on our
  2.7 object (silent movies). QueryInterface now accepts only IUnknown and 2.7 {8bcf1f58}.
  DSOUND is no longer refused: xaudio2.c also has a small DirectSound (Bink's fallback).
- Recenter: the game's forward/origin is taken at the first FOCUSED after READY (headset put on,
  also after it was taken off) and on the Quest's recenter event (a LOCAL space is created only
  so that event comes). Launching from the PC with the headset on a desk put the menu too close.
- Tried and undone: waiting for the eye-copy fence at the next frame instead of at once broke the
  3D picture (swapchain images released before the copy finished).
- Headset screenshot (the Quest's screencap shows no VR layers):
  `adb shell touch /sdcard/Android/data/com.bl2vrport.borderlands2vr/files/shot.req` -> `shot.ppm`
  (left eye, RGB). Host log also goes to `<files>/log.txt` (logcat's ring is too small).
- `tools\build-ffmpeg.ps1` (FFmpeg 7.1 Bink-only static libs, E:\bl2vr\ffmpeg-a64) was built
  before finding the translated Bink; not linked, not needed.
## 2026-12-09: popup gone, launcher window
- "Connection Failed" popup after the title screen: gone in the headset (user confirmed). The headset
  then had the 7 s net timeouts ([IpDrv.TcpNetDriver] / [Engine.DemoRecDriver] ConnectionTimeout and
  InitialConnectTimeout) plus the game-folder listing cache; android_main.c now writes the 7 s values
  every start (ini_defaults). Which of the two fixed it is not proven.
  Script findings: WillowPlayerController.ShowConnectingDialog/UpdateConnecting count ConnectionTimeout
  down and call OnConnectionFailed (dlgConnectionFailed). Spark HttpTimeout (exe 0x140bab215,
  default 30, 5..300) is never read offline. Tools: scratchpad upkdec.cs (LZO), upknames/upkexp/upkcalls.cs.
- WinHTTP "works but no network" shims were tried and reverted (no change on PC).
- native.c: BL2VR_POKE=addr:byte,... changes code bytes in --native runs.
- Launcher: bl2vr/launcher/src/.../LauncherActivity.java (2D panel, MAIN/LAUNCHER); NativeActivity
  keeps only the VR category. Tabs Play (file access + game folder check, Launch Game), VR Settings
  (Quest 2 / Quest 3 presets, render scale, refresh rate, ini graphics), Game Improvements (switches;
  all "coming soon" for now). Writes files/launcher.txt: KEY=VALUE env lines and
  "ini [Section] Key=Value" lines; android_main.c reads it before env.txt (env.txt wins).
- BL2VR_REFRESH: XR_FB_display_refresh_rate after xrBeginSession (xr_quest.c).
- Loading logo: build-quest.ps1 adds com.oculus.ossplash when bl2vr/launcher/assets/vr_splash.png exists.
- Launcher art: launcher/assets/launcher_art.jpg (from the user's key art, 1600 px).
- Loading logo: launcher/assets/vr_splash.png = user's logo, tight crop 1968x972 (Quest sizes the
  splash by pixel size; 942 px wide was too small). Confirmed showing.
- Hybrid launch fix: launcher activity has MAIN+DEFAULT+LAUNCHER+com.oculus.intent.category.2D; the
  NativeActivity MAIN+DEFAULT+VR, android:process=":vr_process"; launcher starts it with
  ActivityOptions.setLaunchDisplayId(0) from getBaseContext(), NEW_TASK|CLEAR_TASK, then
  finishAndRemoveTask(). Without that the game ran inside the panel as a black rectangle.
  dumpsys still says mode=multi-window for the VR task; that is normal (session reached FOCUSED).
- Sprint (launcher switch BL2VR_SPRINT): android_main.c game_improvements() adds/removes
  Bindings=(Name="MotionController_Left_Thumbstick",Command="SprintPressed | OnRelease SprintReleased")
  under [WillowGame.WillowPlayerInput] in WillowInput.ini (tested add/remove on the headset).
  WillowPlayerInput.InputAllowsSprint needs bCanSprint, set each tick in PlayerInput() from forward
  input. Not yet confirmed in gameplay (PC script cannot point at NEW GAME). The _Touch key names are
  capacitive touch, the plain MotionController_* keys are presses.

## 2026-12-09: Game Improvements that work (launcher switches -> android_main.c game_improvements)
- swscanf_s implemented (shims_crt.c); the game calls swscanf_s("0001","%x") during "Searching for new content".
- ini_line_set(user, file, section, prefix, line): drops every line starting with prefix, puts line under section; writes only on change.
- Sprint (BL2VR_SPRINT): MotionController_Left_Thumbstick -> "SprintPressed | OnRelease SprintReleased". Confirmed on headset.
- Tighter HUD (BL2VR_HUD_TIGHT, BL2VR_HUD_SCALE default 0.80): "SetHUDScale x" (native exec) on MotionController_Left_Thumbstick_Touch. Confirmed.
- Exact aim (BL2VR_EXACT_AIM): "set WillowWeapon bDisableWeaponSpread True" on the same touch binding (joined with " | "); AddSpread returns BaseAim when set. Confirmed.
- Hand loot v1 (BL2VR_HAND_LOOT, BL2VR_LOOT_REACH default 110): WillowGame.ini [Engine.PlayerController] InteractDistance (512 normally). Built, NOT tested: unknown whether BL2 VR's use trace starts at the hand or the head.
- Hand loot v1 result (headset): the short InteractDistance works but the use search starts at the HEAD ("only walking up"). Launcher switch set back to coming soon.
  InteractDistance is PlayerController +0x848 (found with BL2VR_FINDF=449A5000 on PC, value 1234.5). The only float read of it in the exe:
  0x140407A30 (subss [rcx+0x8f4]; min with [rcx+0x848]; calls 0x1403f0ad0). PC runs stop at FrontEnd_Legal, even with -GameArgs Glacial_P, so it was never hit on PC.
  Moving the search to the hand needs a guest-function hook in the recompiled build (none exists yet).
- native.c: BL2VR_FINDF=hex32[,seconds] scans memory for a value and arms hardware read/write watches (all threads).
- Script patches in memory (host/script_patch.c, started from main.c for PC and Quest): a thread scans writable memory
  every 5 s for a function's in-memory bytecode (file refs 4 bytes -> 8-byte pointers; pattern with wildcards) and writes a change.
  Manual reload (BL2VR_MANUAL_RELOAD): WillowPlayerController.CheckReload (called by WeaponActionComplete) gets 04 0B (return).
  PC: found once at the main menu ("script patch: CheckReload (manual reload) at ..."). Quest: built, not yet installed (headset unplugged).
- native.c: BL2VR_FINDB=hexbytes (with BL2VR_FINDF) dumps every place those bytes are in memory.
- Flat cutscenes switch removed from the launcher (user's list: cutscenes are already flat).
- First Quest test: still auto-reloaded. Second path: WeaponFiring.AbortRefireShared calls StartReload when firing stops empty;
  its "07 4B 00" (if) becomes "06" (jump to the else) at script offset 40. Both patches apply on Quest in ~30 s.
- Reload button in BL2 VR = right grip (user). Hip magazine (BL2VR_HIP_MAG, shims_ovr.c ovr_GetInputState): left grip with the
  left hand 0.45-1.1 m below the head and < 0.5 m beside it takes a mag (left grip hidden from the game), left hand within
  0.18 m of the right hand presses right grip 0.25 s. Logs "ovr: magazine taken from the hip" / "magazine in, reload". No mag model.

## 2026-12-09 (later): speed, looks, outlines
- Manual reloading + Magazine on the hip: locked as "coming soon" in the launcher (user: last thing to do). Code stays (script_patch.c, shims_ovr.c).
- Launcher: "coming soon" switches are forced to 0 (a stale HAND_LOOT=1 kept the short pickup reach).
- Perf at the start: 25-38 fps menu, ~15 fps in game; GPU 83-87% busy at 525 MHz (top clock) -> GPU- and CPU-bound.
- xr_quest.c: extensions picked from xrEnumerateInstanceExtensionProperties; XR_EXT_performance_settings
  (BL2VR_PERF 0-3, default 3 boost; log "xr: CPU/GPU level 3: 0 0") and XR_FB_composition_layer_settings
  sharpening (BL2VR_SHARPEN 0/1/2, default 1; off by itself if xrEndFrame refuses). Both accepted on Quest 2.
- ini defaults: bAllowSeparateTranslucency, AllowSubsurfaceScattering, AllowRadialBlur = False. Q2 preset: Skeletal/Particle LOD bias 1.
- [SystemSettingsPCVR] is applied over [SystemSettings] in VR (DetailMode=0, FXAA=False, ...). ini_set mirrors every
  [SystemSettings] key into it (existing keys only). DetailMode default/Q2 preset = 0 (what VR always used).
- Black outlines: WillowEngineMaterials.WillowScenePostProcess EdgeDetectionPostProcessEffect TexelOffset=2 (render pixels).
  "set EdgeDetectionPostProcessEffect TexelOffset <2*RES_SCALE>" on the left-stick touch binding (BL2VR_OUTLINE overrides);
  launcher: outline width choice + "Smooth edges (FXAA)". Not yet judged in the headset.

## 2026-12-09 (evening): CPU profile, foveation, memory (user away, headset not worn)
- CPU profile (simpleperf from the NDK, app is profileable): a large share was recompiler overhead: rt_find_fn
  (indirect-call hash lookup), @plt stubs and import_dispatch. Fixes: per-thread 1024-entry cache in rt_find_fn (rt.c),
  -Wl,-Bsymbolic for the a64 link (build-gen.ps1, calls inside libbl2vr.so skip the PLT), import counter only with
  BL2VR_TRACE_DLL. Not re-profiled in game yet (needs the headset worn: the XR session stays idle otherwise).
- android_main.c pin_threads: every 3 s, RenderingThread -> core 7 (2.84 GHz), other threads -> 4-6.
  BL2VR_PIN=0 or BL2VR_ONE_CPU turns it off. Log "cpu: RenderingThread (tid) on core 7, ...".
- Draw distance: ini MaxDrawDistanceScale (default 0.75 on Quest 2, 1.0 Quest 3), launcher choice.
- DXVK changes now live in bl2vr\dxvk\overlay\src\dxvk\ (whole files copied over the source copy by build-dxvk.ps1).
  To change another DXVK file: copy it from E:\bl2vr\src\dxvk-native-master into the overlay and edit there.
- Fixed foveated rendering (BL2VR_FFR 0-3, launcher choice, default 0 until seen in the headset):
  dxvk_adapter.cpp enables VK_EXT_fragment_density_map + the feature (log "bl2vr: foveated rendering on");
  dxvk_framebuffer.cpp gives render passes whose targets are one stereo eye texture (all same size, 1 sample,
  >= 1600 wide, 1.80-2.20:1) DxvkRenderPassFormat.fdm = size (part of eq/hash, so pipelines follow);
  dxvk_renderpass.cpp adds the R8G8 density map as last attachment (load, GENERAL, VkRenderPassFragmentDensityMapCreateInfoEXT);
  dxvk_device.cpp bl2vrDensityMap makes one map per size (32x32 texels on Quest 2): full density within r1 of each
  half's centre, half to r2, quarter outside (level 1: 0.55/0.85 no quarter, 2: 0.45/0.70, 3: 0.35/0.60).
  Quest 2 test: only "2040x1112 (density map 64x35)" gets it, no Vulkan errors, game runs to the front end.
  The first version also caught a flat 1920x1080 target (16:9): the ratio test excludes it now.
  NOT yet seen in the headset: check that edges look soft but not broken, and the fps gain. The eye's optical centre is
  a little towards the nose (asymmetric FOV); the map uses the half's centre.
- GPU memory (dxvk_memory.cpp): DXVK 1.9.2 never freed chunks. Now empty chunks are freed (one empty spare kept per
  memory type), chunks are 64 MB (was 128) and 16 MB for CPU-visible memory. Front-end menu: GL mtrack 953 -> 696 MB,
  MemAvailable 883 -> 1138 MB. Log "bl2vr: GPU memory heap 0: allocated X MB, in use Y MB" + per-type lines every 64 MB step
  (app_process64_dxgi.log). Native heap at the menu is 1.6 GB (the game's own); gameplay numbers still to measure.
- The game process is "com.bl2vrport.borderlands2vr:vr_process" (pidof on the package name finds nothing).
## 2026-12-09 headset results
- Baseline (FFR off, after loading the save): 19-20 fps in game, GPU 88% busy, ~37 ms GPU per frame -> GPU-bound
  (before today ~15 fps). CPU profile now flat: rt_find_fn 2.5%, import_dispatch 1.4%, tlsdesc_resolver 1.25%.
- Gameplay memory: GL mtrack 735 MB, native heap 1.8 GB, MemAvailable 766 MB, swap almost unused.
- Foveation (VK_EXT_fragment_density_map) LOST: all eye-size passes 15-17 fps / ~50 ms, scene (depth) passes only
  17-19 fps / ~45 ms, and the user saw black patches on screen. Removed from the launcher; BL2VR_FFR stays 0 (code
  kept in the DXVK overlay, off unless BL2VR_FFR is set). Likely cause: the images are not created SUBSAMPLED, so the
  driver upscales on every store, and the post passes / depth reads see the coarse result.
## 2026-12-09 two-handed hold, launcher music, crosshair
- Two-handed hold (BL2VR_TWO_HAND=1, shims_ovr.c two_hand): left grip with the left hand in front
  of the gun turns the right pose along the right->left hand line. While holding, the left hand takes
  the gun's orientation, rolled BL2VR_TWO_HAND_ROLL degrees (default 90, "sideways"), and reports
  touch bits LIndexTrigger|LThumbRest (fingers closed). User: holding works, hand pose not right yet.
- The game's own left-hand grip: WillowPawn.HoldLeftHandIK(IKTag, HoldName) / ReleaseLeftHandIK /
  EnableHandIK / SetHandIKTarget, skel control SkelControlLeftHandGripWeapon, found by
  WillowPlayerPawn.PostInitAnimTree (LeftHandIK); BodyWeaponHoldDefinition.bLeftHandIKEnabled /
  DefaultLeftHandIKHold. No script caller of HoldLeftHandIK found: it is driven from anim notifies
  (AnimNotify_EnableHandIK, e.g. the jump animation - why both hands grabbed when jumping).
  Using it from left grip needs a way to call UnrealScript functions from the host (GObjects,
  GNames, ProcessEvent in the recompiled exe) - not built yet.
- Launcher music: Audio_Streaming.pck RIFF at 0x519399c = main menu theme (3:36), found with
  BL2VR_LOG_AUDIO=1 on the Quest main menu (0x6d21c1e is the legal-screen ambience).
  tools\make-launcher-music.ps1 -> /sdcard/Borderlands2VR/launcher-music.ogg; LauncherActivity plays
  it looped when the game is found. Launcher also shows "Port by CharlieBear31" bottom left.
- Crosshair: HUD scale 0.80 pulled it toward the centre (headset now 1.00). Looking down the gun it
  is still ~1 deg right of the barrel in the left eye; SetHUDDepth 1000 (BL2VR_HUD_DEPTH) changed
  nothing. shotR.req now takes a right-eye screenshot to tell stereo parallax from a real offset.
- Video skip: A during a non-loading .bik plugs a virtual pad (A) for 1 s (shims_ext.c).
- DXVK: FlushImplicit min interval BL2VR_FLUSH_US=8000 (overlay d3d11_context_imm.cpp): 20-22 fps.
  FFR (fragment density map) was slower and showed black patches: off, out of the launcher.
- 2026-12-09 later: the game's own hold works ("onto the gun right"). getall showed the player anim
  tree's LeftHandGrip (SkelControlLeftHandGripWeapon) and LeftHandIK / RightHandIK
  (WillowSkelControlHandPlacement), strength 0 normally. BL2VR_TWO_HAND=1 now binds left grip
  (MotionController_Left_Grip1, unbound in BL2 VR) to "set <class> StrengthTarget/ControlStrength 1 |
  OnRelease ... 0" (android_main.c), and shims_ovr.c hides left grip unless the two-handed hold is
  active, so the binding follows the hold. My own left-hand pose is off (BL2VR_TWO_HAND_POSE=1 brings
  it back). Class-wide set also switches RightHandIK on: check the right hand. Game log lines
  ("Log: ...") are in log.txt, so getall is a working inspection tool (BL2VR_GRIP_CMD for tests).

## 2026-12-09 night: performance (CPU + GPU) and loading screens
- Left grip pose snapping (BL2VR_TWO_HAND_POSE) is off by default again; the grip.txt live tuning stays
  in the code. "exec <file>" from a key binding could not find files in Binaries\ or Binaries\Win64
  (ExecWarning ..\..\Binaries\x.txt) - not solved, parked with the grip.
- Memory on the Quest 2 (dumpsys meminfo): ~2.1 GB at rest, ~2.6 GB in a level; MemAvailable ~0.9 GB.
- simpleperf in a level (`simpleperf record --app com.bl2vrport.borderlands2vr`, -p is refused):
  game thread 87% busy (the limit, ~45 ms/frame), DXVK CS thread 76% (half in vulkan.adreno.so),
  RenderingThread 71% (~7% of it spinning on vkGetEventStatus/clock_gettime for query results).
  Game thread: flat over f_*; rt_find_fn 4.2%, linker tlsdesc_resolver_dynamic 2.5%, import_dispatch 1.4%.
- Fixes (none change the picture):
  - rt/cpu_ext.h: per-thread host data in Cpu.user (no __thread in libbl2vr.so hot paths: each
    access is a tlsdesc resolver call on Android): rt.c call cache, TlsGetValue/TlsSetValue/
    FlsGetValue values; GetCurrentThreadId returns c->tid (thread_main/main.c/xaudio2.c set it to the
    Windows id; mixer keeps 1 as before). TlsGetValue no longer clears the last error.
  - rt/cpu.h LD16/ST16: two 8-byte ldapr / stlr instead of a plain 16-byte access + dmb (full
    rebuild of the generated code).
  - DXVK BL2VR_HDR11=1 (test option, overlay d3d11_texture.cpp + view_rtv/srv): RGBA16F render
    targets (no UAV/CPU access/MSAA) are stored as B10G11R11_UFLOAT, half the bytes for every
    scene copy. dxvk_context.cpp copyImage warns "copy between texel sizes" if a copy mixes formats
    (none seen). Needs a look in the headset (alpha of scene colour is lost).
- Loading screens: ovr_SubmitFrame only took the EyeFov layer; a frame without one stayed open
  (no xrEndFrame), so the headset went black. Now quad layers (type 3) become XrCompositionLayerQuad
  (own swapchain per quad, blit through an RGBA image, VIEW space when head-locked, game space ->
  standing space by get_pose_standing), drawn over the eyes, and a frame without an eye layer ends
  with the quads alone (xr_end_quads_only). Log: "ovr_SubmitFrame: N layers, types mask X",
  "xr: quad layer ...", "xr: frame without an eye layer". Not yet seen in the headset.
- 72 fps is out of reach (game thread ~3.5x, GPU ~2.5x too slow); a steady 36 is the target.
- Launcher music for Steam-downloaded installs needs Wwise Vorbis decoding on the headset
  (vgmstream or ww2ogg + libvorbis sources: a download, not done yet).
## 2026-12-09 late: launcher music made on the headset
- Steam-downloaded installs had no launcher-music.ogg (only the PC script made it). Now the launcher
  makes it once when the game is found and the file is missing: MusicMaker.java ->
  libwemdec.so (launcher\jni\wemdec.c; tools\build-wemdec.ps1 builds it into E:\bl2vr\wemdec,
  build-quest.ps1 packs it). Sources (user OK to download): vgmstream master, libogg 1.3.5,
  libvorbis 1.3.7 in E:\bl2vr\src\music-*.
- Same steps as the PC: RIFF stream at 0x519399c in Audio_Streaming.pck -> vgmstream (no loops)
  -> gain to -16 dB RMS (the menu theme's RMS is 1.2 dB under its LUFS) + soft limiter to
  -1.5 dBFS -> libvorbis q0.5. Checked on the Quest 2: 3:36, -14.9 LUFS, peak -1.1 dBFS
  (PC file: -15.0 LUFS, -1.1 dBFS); about 10 s of CPU in a background thread. A failure leaves
  the launcher quiet (one try per launcher run).
- Crosshair: SetHUDOffset exists (two values, XOffset and YOffset); "SetHUDOffset -100 0" gave
  "Bad or missing property 'YOffset'". Parked by the user before the next format was tried.

## 2026-12-10 early: frame rate 17 -> 22-27 fps, launch 98-117 s -> 77-82 s
- pc2c64 promoted RAX..R15 as range(0, 0x80): wrong, Ghidra puts R8..R15 at 0x80..0xb8. Fixed for
  the exe and the DLLs (dlls step: rerun pc2c64 only, p-code is already exported). Game thread
  87% -> 31% busy in a level, but fps stayed 17: the stages took turns.
- Off-CPU profile (simpleperf --trace-offcpu --call-graph fp, works on the game): rendering thread
  55% in vkWaitForFences in xr_submit (the copy fence covers the whole frame's GPU work), game
  thread 70% waiting for it. Fix: frame end on a helper thread (xr_quest.c fin_main): it waits the
  fence, releases, xrEndFrame, then begins the next frame; views sent = the layer's RenderPose
  (matches the located view within 0.4 mm / 0.04 deg at rest). BL2VR_ASYNC_END=0 = old path.
  Level 22-27 fps, user: picture looks right.
- Launch: DXVK's state cache recompiled ~2700 pipelines every start (Adreno compiler, 5 threads).
  dxvk_pipecache.cpp now loads/saves the VkPipelineCache (app_process64.vkpc, ~10.6 MB):
  title menu 77-82 s. A DXBC->SPIR-V cache (app_process64.spvc) was tried: 21960 shaders,
  120 MB zlib, no gain (89 s); off unless BL2VR_SPVC=1.
- Launch timeline (host log now has [seconds]): 0-3 s program/DLLs/Vulkan, 3-25 s the game's
  initial load (161294 objects), 25-44 s legal screen, 44-80 s nothing logged until the title.
- Menu pointer follows the last controller that pulled its trigger (the game's own behaviour);
  locking it to one hand was offered, no answer yet.
- GPU after the frame-end fix: 99% busy at 24-27 fps. BL2VR_GPU_PROF + RP_STATS (big pass ends now
  logged by DxvkContext operation): per frame ~1 main scene pass 12-13 ms (~500 draws), 5 short
  reopenings of the fp16 scene + depth 9.3 ms (load+store bandwidth), 14 framebuffer switches,
  7 copies of the bound scene colour/depth (UE3 scene colour/depth resolves for translucency,
  distortion, soft particles), 4 clears of other targets (folded into the next pass, not waste).
  The reopenings follow from in-pass copies Vulkan cannot do; no look-preserving cut found yet.
- Menu pointer locked to one hand (confirmed on the headset 2026-12-10: log "laser: locked to the
  right hand", user: left trigger no longer moves it): the natives WillowPlayerController.SetLaserToHand_Left
  (0x14102fb50) / _Right (0x14102fb90) are registered from {name, fn} pairs at 0x141c5d0a0; before the
  game starts script_patch.c points the other hand's slot at the chosen one. BL2VR_LASER_HAND=right
  (default) | left | both (the game's own: last trigger pulled).

## 2026-12-10: version 0.3
- First-boot launcher defaults = the settings the port is tested with (user's headset): Quest 2
  graphics unchanged; sprint, tighter HUD at 100%, exact aim, two-handed guns, movie skip on.
  Checked by running LauncherActivity.defaults(s, 2) on the PC (javac + android.jar + maven jars)
  against the headset's launcher.txt: identical 28 lines.
- Crosshair parked again: it sits right of the sights in BOTH eyes (L ~25 px, R ~48 px at 1440 wide),
  so the aim line and the gun model differ; bullets follow the crosshair. SetHUDOffset is
  (int Index, float X, float Y, float Z), comma-separated; "0,-10,0,0" moved nothing visible.
  Next: read GlobalsDefinition ProteaFirstPersonHandOffset / ProteaFirstPersonArmsOffset /
  ProteaAimArmsOffset / ProteaPlayerGunPitchOffsetInDegrees with getall (BL2VR_GRIP_CMD; env.txt must
  be on the headset before the game starts) and move the gun model, not the crosshair.
  BL2VR_HUD_OFFSET=i,x,y,z stays as a test option.
- Launcher: "Multiplayer (coming soon)" added as a locked item at the end of Game Improvements
  (user asked). BL2VR_MULTIPLAYER does nothing; the page forces it to 0 like the other locked items.
- Crosshair offline: GD_Globals.General.Globals (Startup.upk) overrides ProteaFirstPersonHandOffset
  to (0,0,0) (class default (10,0,0)); ArmsOffset (0,10,0), AimArmsOffset (-33,0,-3) are class
  defaults. MotionControllerOculus etc. are only the controller meshes. Property reader:
  scratchpad upkprops.py (export table + tagged properties; not in the repo yet).

## 2026-12-10 (night): player reports, version 0.4 (headset charging, nothing tested on it)
- Quest 3 report: "eyes rendered opposite" with the launcher's Quest 3 preset, fine with the Quest 2
  preset on the same headset. Both xr_submit paths (upscaler and plain copy) read eye e from layer
  eye e; no swap found by reading. Prime suspect: FXAA=True, which only the Quest 3 preset set;
  Gearbox's [SystemSettingsPCVR] always forces FXAA=False, so UE3's FXAA never ran in stereo.
  0.4: FXAA False in both presets and once for every 0.3 install (launcher key BL2VR_FIX_04);
  toggle text says experimental. xr: first-frame log of both eyes (texture, region, FOV).
  To confirm on the Quest 2: push scratchpad env-fxaa.txt (only FXAA=True) as env.txt, start the
  game, take shot.req + shotR.req in a level; if the eyes look swapped FXAA is it. If not, try
  env-q3.txt (whole Quest 3 preset) and bisect. Restore env.txt afterwards.
- Steam report: "the window just disappears" while downloading. Cause not found. Hardening:
  - uncaught exceptions (any thread) -> files/launcher-crash.txt, shown on the Play page next start;
  - files/steam-log.txt: every download state change (status lines only, no password/token);
  - largeHeap; DownloadService started with startService after the state is busy (was
    startForegroundService before set(CONNECTING): a quick failure could stop it before
    startForeground, which Android punishes by closing the app); notification cancelled on stop;
  - DepotDownloader progress callbacks wrapped (they run on its threads).
  To reproduce: Check and repair from Steam on the headset with the saved sign-in, watch logcat
  bl2vr-steam and AndroidRuntime.
- README: "Problems" section (swapped eyes -> FXAA off; where the crash/steam logs are).- Tested on the Quest 2 (0.4 build): whole Quest 3 preset + FXAA=True -> eyes fine (user) and both eye
  shots normal. FXAA is NOT the cause; change reverted (Q3 preset FXAA True again, no migration).
  The first-frame log on the Quest 2 with that preset: eye 0 region 0,0, eye 1 region 1464,0 of one
  2904x1584 texture, plain copy, fov L-54 R40 / L-40 R54: correct. The swap is Quest 3 hardware only:
  ask the reporter for log.txt (README Problems asks for it).
- Steam "Check and repair" with the saved sign-in on 0.4: CONNECTING -> DONE in 8 s, no crash,
  steam-log.txt written. The reported disappearance (fresh download) is not reproduced.
## 2026-12-10 (afternoon): one default, crosshair and left-hand hunts
- Launcher: no Quest 2 / Quest 3 buttons (user). One "Reset to default settings" button (VR Settings);
  defaults(s, reset) = the user's own settings for every headset (checked on the PC against the
  headset's launcher.txt: identical). Installs still on the 0.3 Quest 3 preset (1.00/0/90 Hz) are moved
  once (BL2VR_Q3_04); every finished Game Improvement switched on once (BL2VR_IMPROVEMENTS_04).
- Each start keeps the previous log as log.old.txt (a launch sometimes stays black; user restarted
  and the log was gone; cause unknown).
- Crosshair ~2 deg right of the sights. Dead ends (each confirmed in the headset, all env-gated, harmless):
  - UGlobalsDefinition::GetWeaponSpecificAimRotationOffset 0x140e223d0 (per weapon type table, Yaw
    +455..+637): never called in play. Hook bl2vr_hook_140e223d0 (BL2VR_AIM_YAW_SCALE etc).
  - BL2VR_HMD_TYPE=16 (Rift S): read at start, no change.
  - AWillowPawn::GetAimDirection 0x140ef9b10 (vtable 0xbd8; controller vtable +0x480 gives the aim
    rotator): never called. Hook via new rt_override() (rt.c, wins over the gen tables for indirect
    calls) + build-gen.ps1 -D for direct calls (gen_202.c). BL2VR_AIM_TURN.
  Next: find what places Protea_3DReticle (ReticleDef: TraceLength 4000, ReticleOffset 10) and what
  fires: probably WillowWeapon / WillowPlayerController code; GetPhysicalFireStartLoc / GetAimGun
  natives are candidates. Tools: scratchpad nativeslot.py (exec name -> slot, fn), vtslot2.py (all
  vtables' entry at a slot), upkname.py (name index -> name).
- Left hand on left grip: user wants the normal (flat) two-handed animation, as during a jump (B).
  BL2VR_TWO_HAND_POSE=1 snapping looked like a floating hand. bAreArmsUsingMotionControllers=False on
  WillowPlayerPawn: set (getall confirmed) but nothing changed. The arms switch between "Protea" VR
  arms and legacy arms with SetDualWieldSwitch / SetLeftSideControl (DualWieldActionSkill
  OnMidSkillSwitchToLegacyArmsAnimTree), not reachable from the console: needs a script patch.
## 2026-12-10 (evening): left-hand findings, sharper textures
- Left hand (parked by the user): the VR hands are one mesh (GearboxSkeletalMeshComponent_6,
  Protea_Hands_Siren_Cutoff, AnimTree Protea_AnimTree_PlayerHands with VR_LHand / VR_LForearm skel
  controls). f_140f4fcc0 (gen_202, pawn in RCX) writes those controls every frame through
  FindSkelControl ([pawn+0x1558]+0x270 vtable +0x18). script_patch.c hooks both: the left controls
  can be faded out (strength 0: hand gone) or copied from the right ones (place_on_gun: looked
  broken). Gated by BL2VR_LEFT_ARM=1, off by default. The body mesh (LeftHandGrip / LeftHandIK) is
  hidden in VR, so those controls never show. "The other hand model" seen during a jump is not
  identified yet: record it first.
- Launcher: no Game Improvements tab; finished improvements always on, unfinished always off.
- Textures: BL2 VR's [SystemSettingsPCVR] has TextureQuality=2, the low-end PC bucket
  (WillowCompat.ini: bucket 1 = 2, bucket 5 = 0, so 0 = high). Default now 1 (Normal), launcher
  "Texture detail" Low/Normal/High; the streaming pool ([TextureStreaming] PoolSize=160) caps memory.
- Texture mip bias (DXVK overlay d3d11_sampler.cpp, BL2VR_LOD_BIAS, launcher "Texture sharpening"):
  "auto" = log2(render scale) with the upscaler on (-0.415 at 75%), on linear mipmapped samplers
  only. Log "bl2vr: texture mip bias X" (app_process64_d3d11.log). Not yet seen in the headset:
  check sharpness, shimmer and fps; Texture detail High needs a memory check (dumpsys meminfo).
- Still a test option for speed: BL2VR_HDR11=1 (fp16 scene targets as B10G11R11, half the bytes
  of the 9 ms of scene reopenings). Needs a headset look.- 2026-12-10 late, headset results: texture mip bias full log2(0.75) shimmered on far floors; auto is
  now half (-0.21, log line confirmed). BL2VR_HDR11 in a level: ~30 fps (24-27 before), user saw no
  colour change -> on by default (BL2VR_HDR11=0 off). Bloom=False: 26-28 fps, no gain, stays on.
  ini_defaults now resets Bloom / FloatingPointRenderTargets / bAllowDownsampledTranslucency every
  start, so env.txt "ini" tests do not stick in the user ini. Not tested yet: downsampled translucency
  (scratchpad env-dstrans.txt), render scale 0.70, a steady 36/24 fps cap.- 2026-12-15: black ring when aiming = BL2 VR's own tunnel vision (comfort): eye shots showed the
  oval in the game's picture; the game's eye FOV never changed (new "ovr: eye N fov" change log in
  shims_ovr.c). Now off for everyone: the left-stick touch binding sets WillowPlayerController
  TunnelVisionOption / TunnelVisionWhileScopedOption / TunnelVisionInVehiclesOption /
  TunnelVisionStrength to 0 (BL2VR_TUNNEL_VISION=1 keeps the game's). User: ring gone.
- Speed tests 2026-12-15 (all dropped, env-gated or reset every start by ini_defaults):
  - bAllowDownsampledTranslucency=True: 23-24 fps, no gain.
  - ScreenPercentage at runtime ("scale set ScreenPercentage 70" on grip): the VR viewport never
    changed -> no dynamic resolution through the game.
  - InstancedStereo=True: picture "all messed up".
  - BL2VR_HALF=1 (DXVK dxvk_shader.cpp bl2vrRelaxPrecision: RelaxedPrecision on fragment float
    maths): "looks wrong", no clear fps gain (22-28).
  - BL2VR_FOV_MARGIN (shims_ovr.c eye_fov, wider render FOV against reprojection edges): built, not
    needed (the ring was tunnel vision), untested.
  Not done: proper foveation (needs SUBSAMPLED images + subsampled samplers through all of DXVK),
  Application SpaceWarp (needs a steady 36 fps first; the game is at 24-30).
## 2026-12-22 (overnight, headset not worn: nothing below is checked in the headset)
- LauncherActivity and the Steam download are gone (2026-12-19): BootActivity shows the logo and
  starts the game. It now also wants Engine and Gearbox\Config\GearboxEngine.ini before starting.
- First run on a fresh install had none of the ini settings or bindings (the ini files did not exist
  yet). CloseHandle now tells android_main when the game writes an .ini in the user folder
  (host_ini_written), which applies them at once. To check: log.txt of a first start has "ini:" lines.
- Logs: log.old2.txt keeps one more start.
- Open: jump dump test for the left grip (scratchpad env-jumpdump.txt), crosshair
  (env BL2VR_GRIP_CMD=set GlobalsDefinition ProteaFirstPersonHandOffset (X=0,Y=-4,Z=0) first:
  does the gun model move?), black start (cause unknown).
- Crosshair attempt (same day, unverified): script_patch.c turns the VR right hand's BoneRotation
  yaw by BL2VR_GUN_YAW (default 2 deg right) after the arm update 0x140f4fcc0. Judge looking down
  the sights; wrong way -> -2, off -> 0 (env.txt). Decompile: the update only writes bone
  translation/rotation, never control strength, so nothing there switches the left arm.
- Meta docs: Quest 2 has no CPU/GPU level trading (Quest 3 only); GPU 5 needs dynamic resolution;
  the host already asks for BOOST. No free clock headroom.
## 2026-12-26 Quest 3S (user's new headset)
- Cores are 0-5 (2 x 2.05 GHz, 4 x 2.36 GHz). pin_threads assumed Quest 2's 4-7: core 7 does not
  exist, so every thread but RenderingThread was confined to cores 4 and 5. Now no pinning under 8
  cores. Same for Quest 3 users of the released APKs.
- Quest 3 / 3S profile (BootActivity): render scale 0.9, outline 1.7, texture High, anisotropy 8,
  draw distance 1.0, texture pool 320; manifest trade_cpu_for_gpu_amount=1. Not yet measured.
- To check: fov of the runtime's views against the hardcoded Quest 2 eye FOV (shims_ovr.c).- Later on the 3S (2026-12-26): sound stayed muted after sleep (the stream reopened while hidden is
  muted by appOps) -> reopen on FOCUSED, none while muted. Tunnel vision was still on (the ini binding
  only acts on a left stick touch) -> PlayerController +0xd9a..+0xd9f cleared (script_patch.c). Dark
  corners = the game's vr.HiddenAreaMask -> off. Laser changed hands with the natives locked -> the
  virtuals +0xcd0/+0xcd8 locked too. Quest 3 at scale 0.9 ran the title scene at ~40 fps -> scale and
  draw distance back to the Quest 2 values. None of these five checked in the headset yet.
- Laser, third try: the input key handler 0x140c1a100 flips controller +0x844 bit 0x10000 on the other hand's trigger; wrapped (script_patch.c, build-gen.ps1 gen_158). Gun angle live: <files>/gun.txt (yaw degrees). Profile setting 115 read as 1 = Walk + Jump.

- 2026-12-26 crosshair (still open; user: move the crosshair, never the gun): right-wand BoneRotation yaw (gun.txt) is not wanted; controller +0x23a4 is a zero grip offset, not the aim (aim.txt -25: nothing moved; default 0). Measured in eye shots: crosshair ~25 px right, ~22 up of the front sight. Next: find the reticle placement (pawn tick 0x140f67b70: 0x140f62100 -> obj+0xa00 vtable 0x2d0(pawn); weapons pawn+0x5d0/0x5d8 vtable 0xa90; or find pawn->Reticle at runtime).
