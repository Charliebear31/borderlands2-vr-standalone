# Builds libwemdec.so (arm64 Android): the launcher's on-headset music maker (launcher\jni\wemdec.c)
# = vgmstream (Vorbis only, no ffmpeg/mpg123/...) + libogg 1.3.5 + libvorbis 1.3.7.
# Sources (downloaded 2026-12-09, user OK; each unpacked in its own folder, left untouched):
#   E:\bl2vr\src\music-vgmstream\vgmstream-master   github.com/vgmstream/vgmstream (master)
#   E:\bl2vr\src\music-ogg\ogg-1.3.5                github.com/xiph/ogg v1.3.5
#   E:\bl2vr\src\music-vorbis\vorbis-1.3.7          github.com/xiph/vorbis v1.3.7
# Output: E:\bl2vr\wemdec\libwemdec.so (build-quest.ps1 puts it in the APK).
$ErrorActionPreference = 'Stop'
$root  = 'C:\Users\ilove\pvz-wiiu-port'
$vgm   = 'E:\bl2vr\src\music-vgmstream\vgmstream-master'
$ogg   = 'E:\bl2vr\src\music-ogg\ogg-1.3.5'
$vorb  = 'E:\bl2vr\src\music-vorbis\vorbis-1.3.7'
$bdir  = 'E:\bl2vr\wemdec'
$ndk   = "$root\buildtools\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin"
$ninja = (Get-ChildItem "$root\buildtools\ninja" -Recurse -Filter ninja.exe | Select-Object -First 1).FullName
New-Item -ItemType Directory -Force "$bdir\inc\ogg" | Out-Null

# libogg's generated header (configure normally writes it)
@'
#ifndef __CONFIG_TYPES_H__
#define __CONFIG_TYPES_H__
#include <stdint.h>
typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;
#endif
'@ | Set-Content -Encoding ascii "$bdir\inc\ogg\config_types.h"

function F([string]$p) { $p -replace '\\','/' -replace ':','$:' }
$srcs = @()
foreach ($d in 'base','coding','coding\libs','layout','meta','util') { $srcs += Get-ChildItem "$vgm\src\$d" -Filter *.c | ForEach-Object FullName }
$srcs += Get-ChildItem "$vgm\src" -File -Filter *.c | ForEach-Object FullName
$srcs += "$ogg\src\bitwise.c", "$ogg\src\framing.c"
$srcs += Get-ChildItem "$vorb\lib" -Filter *.c | Where-Object { $_.Name -notin 'barkmel.c','psytune.c','tone.c' } | ForEach-Object FullName
$srcs += "$root\bl2vr\launcher\jni\wemdec.c"

$inc = "-I$bdir\inc -I$ogg\include -I$vorb\include -I$vorb\lib -I$vgm\ext_includes -I$vgm\src -I$vgm\src\base -I$vgm\src\coding -I$vgm\src\layout -I$vgm\src\meta -I$vgm\src\util"
$cflags = "--target=aarch64-linux-android29 -O2 -fPIC -fvisibility=hidden -DVGM_USE_VORBIS -w $inc" -replace '\\','/'
$sb = [Text.StringBuilder]::new()
[void]$sb.AppendLine("cc = $(($ndk -replace '\\','/'))/clang.exe")
[void]$sb.AppendLine("cflags = $cflags")
[void]$sb.AppendLine('rule cc')
[void]$sb.AppendLine('  command = $cc $cflags -MMD -MF $out.d -c $in -o $out')
[void]$sb.AppendLine('  depfile = $out.d')
[void]$sb.AppendLine('  deps = gcc')
[void]$sb.AppendLine('rule link')
[void]$sb.AppendLine('  command = $cc --target=aarch64-linux-android29 -shared -Wl,--no-undefined -Wl,-z,max-page-size=16384 -o $out @$out.rsp -lm -llog')
[void]$sb.AppendLine('  rspfile = $out.rsp')
[void]$sb.AppendLine('  rspfile_content = $in')
$objs = @()
$seen = @{}
foreach ($s in $srcs) {
  $n = [IO.Path]::GetFileNameWithoutExtension($s)
  $tag = Split-Path (Split-Path $s -Parent) -Leaf
  $o = "$bdir\obj\$tag`_$n.o"
  if ($seen[$o]) { $o = "$bdir\obj\$tag`_$n`_2.o" }
  $seen[$o] = 1
  $objs += $o
  [void]$sb.AppendLine("build $(F $o): cc $(F $s)")
}
[void]$sb.AppendLine("build $(F "$bdir\libwemdec.so"): link $(($objs | ForEach-Object { F $_ }) -join ' ')")
New-Item -ItemType Directory -Force "$bdir\obj" | Out-Null
[IO.File]::WriteAllText("$bdir\build.ninja", $sb.ToString())
$ErrorActionPreference = 'Continue'   # ninja's progress lines must not count as errors
& $ninja -C $bdir | Where-Object { $_ -match 'error|FAILED' }
if ($LASTEXITCODE -ne 0) { throw 'wemdec build failed' }
"built $bdir\libwemdec.so ($((Get-Item "$bdir\libwemdec.so").Length) bytes)"
