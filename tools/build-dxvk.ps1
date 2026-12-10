# Builds DXVK (dxvk-native 1.9.2, misyltoad/dxvk-native master) for the Quest: arm64 Android
# libdxvk_d3d11.so + libdxvk_dxgi.so with a headless WSI (no window; the picture goes through
# OpenXR). Source zip unpacked at E:\bl2vr\src\dxvk-native-master (left untouched); the build
# works on a copy, E:\bl2vr\dxvk-src, with bl2vr\dxvk\*.cpp added and three meson.build edits.
# Output: E:\bl2vr\dxvk-a64\src\{d3d11,dxgi}\libdxvk_*.so
param([switch]$Clean)
$ErrorActionPreference = 'Stop'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$src0 = 'E:\bl2vr\src\dxvk-native-master'
$src  = 'E:\bl2vr\dxvk-src'
$out  = 'E:\bl2vr\dxvk-a64'
$py   = "$root\buildtools\msys64\ucrt64\bin\python.exe"
$meson = 'E:\bl2vr\src\meson-1.5.2\meson.py'
$ndkbin = "$root\buildtools\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin"
$ninjadir = Split-Path (Get-ChildItem "$root\buildtools\ninja" -Recurse -Filter ninja.exe | Select-Object -First 1).FullName
# glslangValidator (msys2 ucrt64), echo (msys2 usr/bin, used as the "resource compiler" on native), ninja
$env:PATH = "$ninjadir;$root\buildtools\msys64\ucrt64\bin;$root\buildtools\msys64\usr\bin;$env:PATH"

# fresh copy of the source (guarded: only these two fixed folders are ever removed)
foreach ($d in @($src) + $(if ($Clean) { @($out) } else { @() })) {
  if ($d -in @('E:\bl2vr\dxvk-src', 'E:\bl2vr\dxvk-a64') -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Recurse -Force }
}
Copy-Item -LiteralPath $src0 -Destination $src -Recurse
New-Item -ItemType Directory -Force "$src\src\wsi\headless" | Out-Null
Copy-Item "$root\bl2vr\dxvk\wsi_headless.cpp" "$src\src\wsi\headless\"
Copy-Item "$root\bl2vr\dxvk\dxvk_headless_exts.cpp" "$src\src\dxvk\platform\"
# bl2vr changes to DXVK itself (fixed foveated rendering: dxvk_adapter/device/framebuffer/renderpass),
# whole files copied over the source copy
$ov = "$root\bl2vr\dxvk\overlay"
foreach ($ofile in Get-ChildItem $ov -Recurse -File) { Copy-Item $ofile.FullName (Join-Path $src $ofile.FullName.Substring($ov.Length + 1)) -Force }

function Edit-Text([string]$path, [string]$old, [string]$new) {
  $t = [IO.File]::ReadAllText($path)
  if (-not $t.Contains($old)) { throw "patch target not found in $path : $old" }
  [IO.File]::WriteAllText($path, $t.Replace($old, $new))
}
# SDL2 only when that WSI is used
Edit-Text "$src\meson.build" "lib_sdl2    = dxvk_compiler.find_library('SDL2')" "lib_sdl2    = dxvk_compiler.find_library('SDL2', required : dxvk_wsi == 'sdl2')"
# arm64: the few SSE intrinsics DXVK uses come from a NEON header
Copy-Item "$root\bl2vr\dxvk\util_x86_neon.h" "$src\src\util\"
Edit-Text "$src\src\util\util_bit.h" "    #elif defined(__BMI__)`n    return __tzcnt_u32(n);" "    #elif defined(__BMI__)`n    return __tzcnt_u32(n);`n    #elif defined(__aarch64__)`n    return n != 0 ? uint32_t(__builtin_ctz(n)) : 32;"
Edit-Text "$src\src\util\util_bit.h" "#include <x86intrin.h>" "#if defined(__aarch64__)`n#include `"util_x86_neon.h`"`n#else`n#include <x86intrin.h>`n#endif"
# Android uses the Linux platform code (dlfcn, pthreads, /proc)
Edit-Text "$src\meson.build" "  dxvk_platform = target_machine.system()" "  dxvk_platform = target_machine.system()`n  if dxvk_platform == 'android'`n    dxvk_platform = 'linux'`n  endif"
# the headless WSI
Edit-Text "$src\src\wsi\meson.build" "else`n  error('Unknown wsi')" "elif dxvk_wsi == 'headless'`n  wsi_src  = [ 'headless/wsi_headless.cpp' ]`n  wsi_deps = []`nelse`n  error('Unknown wsi')"
Edit-Text "$src\src\dxvk\meson.build" "elif dxvk_wsi == 'sdl2'" "elif dxvk_wsi == 'headless'`n  dxvk_src += [ 'platform/dxvk_headless_exts.cpp' ]`nelif dxvk_wsi == 'sdl2'"
Edit-Text "$src\include\native\wsi\native_wsi.h" "#elif DXVK_WSI_SDL2" "#elif DXVK_WSI_HEADLESS`n#elif DXVK_WSI_SDL2"
# WCHAR is 2 bytes in the game's structs (DXGI_ADAPTER_DESC.Description[128], DXGI_OUTPUT_DESC...):
# Linux wchar_t is 4, so DXVK wrote twice the bytes into the game's stack buffers (stack cookie
# failure, 0xC0000409, right after device creation). char16_t like Windows, and the two string
# helpers that used wcslen/mbstowcs on it narrow/widen byte by byte (the strings are ASCII).
Edit-Text "$src\include\native\windows\windows_base.h" "typedef wchar_t WCHAR;" "typedef char16_t WCHAR;"
Edit-Text "$src\include\native\windows\windows_base.h" "typedef const wchar_t* LPCWSTR;" "typedef const char16_t* LPCWSTR;"
[IO.File]::WriteAllText("$src\src\util\platform\util_string_linux.cpp", @'
#include "util_string.h"

#include <string>
#include <algorithm>

namespace dxvk::str {

  // bl2vr: WCHAR is char16_t (2 bytes, as on Windows)
  std::string fromws(const WCHAR *ws) {
    std::string s;
    for (; *ws; ws++) s.push_back(*ws < 0x80 ? char(*ws) : '?');
    return s;
  }


  void tows(const char* mbs, WCHAR* wcs, size_t wcsLen) {
    size_t i = 0;
    for (; i + 1 < wcsLen && mbs[i]; i++) wcs[i] = WCHAR((unsigned char)mbs[i]);
    if (wcsLen) wcs[i] = 0;
  }

}
'@)

$f = { param($p) $p -replace '\\','/' }
$cross = "E:\bl2vr\dxvk-android-a64.txt"
[IO.File]::WriteAllText($cross, @"
[binaries]
c = ['$(& $f "$ndkbin\clang.exe")', '--target=aarch64-linux-android29']
cpp = ['$(& $f "$ndkbin\clang++.exe")', '--target=aarch64-linux-android29']
ar = '$(& $f "$ndkbin\llvm-ar.exe")'
strip = '$(& $f "$ndkbin\llvm-strip.exe")'

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8'
endian = 'little'

[built-in options]
cpp_link_args = ['-static-libstdc++']
"@)
if (-not (Test-Path "$out\build.ninja")) {
  & $py -I $meson setup $out $src --cross-file $cross --buildtype release -Ddxvk_native_force=true -Ddxvk_native_wsi=headless `
    -Denable_d3d9=false -Denable_d3d10=false -Denable_tests=false
  if ($LASTEXITCODE -ne 0) { throw 'meson setup failed' }
}
& $py -I $meson compile -C $out
if ($LASTEXITCODE -ne 0) { throw 'build failed' }
Get-ChildItem $out -Recurse -Filter 'libdxvk_*.so' | ForEach-Object { "built $($_.FullName) ($([int]($_.Length/1KB)) KB)" }
