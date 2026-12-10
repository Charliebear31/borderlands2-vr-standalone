# Builds the PC test host: E:\bl2vr\build-x64\bl2vr.exe (translated exe + translated game DLLs
# from dll-bases.txt + bl2vr\host\*.c).
# usage: build-pc.ps1 [-Opt -O1]
param([string]$Opt = '-O1')
$ErrorActionPreference = 'Stop'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$host_src = Get-ChildItem "$root\bl2vr\host" -Filter *.c | ForEach-Object FullName
$gen = @('E:\bl2vr\gen')
foreach ($line in Get-Content "$root\bl2vr\dll-bases.txt") {
  $line = ($line -split '#')[0].Trim()
  if (-not $line) { continue }
  $name = ($line -split '\s+')[0]
  if (-not (Test-Path "E:\bl2vr\dll\$name\gen\gen_table.c")) { throw "$name is not translated yet (tools\dlls.ps1)" }
  $gen += "E:\bl2vr\dll\$name\gen"
}
& "$root\bl2vr\tools\build-gen.ps1" -Target x64 -Opt $Opt -Gen $gen -Extra $host_src -Libs '-static -lpthread -lgdi32'
