# Compiles the generated C (E:\bl2vr\gen) plus bl2vr\rt\rt.c and any extra sources into one program.
# Based on fgm\tools\build-gen.ps1; the guest is 64-bit, so only 64-bit hosts:
#   -Target x64 : Windows x64 PC test host
#   -Target a64 : Quest (Android arm64) shared library, -Out ...\libbl2vr.so
#   -CompileOnly: build the objects only (no link): checks the generated code compiles
# usage: build-gen.ps1 -Target x64 -CompileOnly
param(
  [ValidateSet('x64','a64')][string]$Target = 'x64',
  [string[]]$Gen = @('E:\bl2vr\gen'),     # several dirs = several translated modules (exe, DLLs)
  [string]$Out,
  [string[]]$Extra = @(),
  [string]$Opt = '-O1',
  [string]$BuildDir,
  [string]$Defs = '',
  [string]$Libs = '',
  [switch]$CompileOnly,
  [switch]$KeepGoing
)
$ErrorActionPreference = 'Stop'
$root  = 'C:\Users\ilove\pvz-wiiu-port'
$bin   = "$root\buildtools\llvm-mingw-20261006-ucrt-x86_64\bin"
$ninja = (Get-ChildItem "$root\buildtools\ninja" -Recurse -Filter ninja.exe | Select-Object -First 1).FullName
$bdir  = if ($BuildDir) { $BuildDir } else { "E:\bl2vr\build-$Target" }
if (-not $Out) { $Out = if ($Target -eq 'a64') { "$bdir\libbl2vr.so" } else { "$bdir\bl2vr.exe" } }
New-Item -ItemType Directory -Force $bdir | Out-Null

$cflags = "$Opt $Defs -fno-strict-aliasing -ffp-contract=off -w -I$root\bl2vr\rt"
if ($Target -eq 'a64') {
  # rcpc: acquire loads as ldapr (rt/cpu.h LD*); Quest 2's Cortex-A77 has it
  $cflags += ' -fPIC -march=armv8.2-a+rcpc'
  $ldflags = '-shared -Wl,--no-undefined -Wl,-Bsymbolic'   # -Bsymbolic: calls inside the library go direct, not through PLT stubs (4% of the render thread)
} else {
  # the host exe must not sit at mingw's default base 0x140000000: the game image goes there
  $ldflags = '-Wl,--stack,67108864 -Wl,--image-base,0x200000000'
}
function Esc([string]$p) { $p -replace '\\','/' -replace ':','$:' }

$sb = [Text.StringBuilder]::new()
if ($Target -eq 'a64') {
  $ndk = "$root\buildtools\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin"
  [void]$sb.AppendLine("cc = $(($ndk -replace '\\','/'))/clang.exe --target=aarch64-linux-android29")
} else {
  [void]$sb.AppendLine("cc = $(($bin -replace '\\','/'))/x86_64-w64-mingw32-clang.exe")
}
[void]$sb.AppendLine("cflags = $($cflags -replace '\\','/')")
[void]$sb.AppendLine("ldflags = $ldflags")
[void]$sb.AppendLine('rule cc')
[void]$sb.AppendLine('  command = $cc $cflags $incl -MD -MF $out.d -c $in -o $out')
[void]$sb.AppendLine('  depfile = $out.d')
[void]$sb.AppendLine('  deps = gcc')
[void]$sb.AppendLine('  description = cc $out')
[void]$sb.AppendLine('rule link')
[void]$sb.AppendLine("  command = `$cc `$ldflags @`$out.rsp $Libs -o `$out")
[void]$sb.AppendLine('  rspfile = $out.rsp')
[void]$sb.AppendLine('  rspfile_content = $in')
[void]$sb.AppendLine('  description = link $out')
$objs = @()
for ($m = 0; $m -lt $Gen.Count; $m++) {
  # E:\bl2vr\dll\<name>\gen -> objects <name>_gen_NNN.o
  $leaf = Split-Path $Gen[$m] -Leaf
  if ($leaf -eq 'gen') { $leaf = Split-Path (Split-Path $Gen[$m] -Parent) -Leaf }
  $pre = if ($m -eq 0) { '' } else { $leaf + '_' }
  foreach ($s in (Get-ChildItem $Gen[$m] -Filter '*.c' | ForEach-Object FullName)) {
    $o = "$bdir\$pre" + [IO.Path]::GetFileNameWithoutExtension($s) + '.o'
    $objs += $o
    [void]$sb.AppendLine("build $(Esc $o): cc $(Esc $s)")
    # $env:BL2VR_WATCH_GEN=<module>: that module's code gets FGM_WHERE code watchpoints
    # (host: BL2VR_WATCH=addr,addr logs the registers when those guest instructions run)
    $w = if ($env:BL2VR_WATCH_GEN -and $leaf -eq $env:BL2VR_WATCH_GEN) { ' -DFGM_WHERE' } else { '' }
    # guest-function hooks: calls to f_X in these exe files go to host bl2vr_hook_X, which calls f_X
    # (host\script_patch.c). Only files that call it, never the one defining it (gen_190.c).
    if ($m -eq 0) {
      $bn = [IO.Path]::GetFileNameWithoutExtension($s)
      if ($bn -eq 'gen_202' -or $bn -eq 'gen_213') { $w += ' -Df_140e223d0=bl2vr_hook_140e223d0' }
      if ($bn -eq 'gen_202') { $w += ' -Df_140ef9b10=bl2vr_hook_140ef9b10' }   # AWillowPawn::GetAimDirection
      if ($bn -eq 'gen_158') { $w += ' -Df_140c1a100=bl2vr_hook_140c1a100' }   # input key handler (laser hand)
    }
    [void]$sb.AppendLine("  incl = -I$($Gen[$m] -replace '\\','/')$w")
  }
}
if (-not $CompileOnly) {
  $srcs = @("$root\bl2vr\rt\rt.c") + ($Extra | ForEach-Object { (Resolve-Path $_).Path })
  foreach ($s in $srcs) {
    $o = "$bdir\" + [IO.Path]::GetFileNameWithoutExtension($s) + '.o'
    $objs += $o
    [void]$sb.AppendLine("build $(Esc $o): cc $(Esc $s)")
    [void]$sb.AppendLine("  incl = -I$($Gen[0] -replace '\\','/')")
  }
  [void]$sb.AppendLine("build $(Esc $Out): link $(($objs | ForEach-Object { Esc $_ }) -join ' ')")
  [void]$sb.AppendLine("default $(Esc $Out)")
} else {
  [void]$sb.AppendLine("build objs: phony $(($objs | ForEach-Object { Esc $_ }) -join ' ')")
  [void]$sb.AppendLine('default objs')
}
[IO.File]::WriteAllText("$bdir\build.ninja", $sb.ToString())
# $env:BL2VR_JOBS=N: at most N compiles at once (leave room for a test run)
$j = if ($env:BL2VR_JOBS) { @('-j', $env:BL2VR_JOBS) } else { @() }
if ($KeepGoing) { & $ninja -C $bdir -k 0 @j } else { & $ninja -C $bdir @j }
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host $(if ($CompileOnly) { "compiled $($objs.Count) objects in $bdir" } else { "built $Out" })
