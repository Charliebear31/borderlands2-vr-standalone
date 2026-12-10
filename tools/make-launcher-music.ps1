# Makes the launcher's music from the player's own game files and puts it on the headset:
# one Wwise stream (RIFF .wem) from WillowGame\CookedPCConsole\Audio_Streaming.pck ->
# vgmstream (Wwise Vorbis -> wav) -> ffmpeg (loudness to -16 LUFS, Ogg Vorbis) ->
# /sdcard/Borderlands2VR/launcher-music.ogg. The launcher plays it on a loop when the game is found.
# -Offset: where the stream starts in the package (found with BL2VR_LOG_AUDIO=1: "audio read at"
# lines while the main menu plays). Work files go to E:\bl2vr\music; the game folder is only read.
# Default: the main menu theme (3:36, read from the main menu on the Quest 2026-12-09).
param([string]$Offset = '519399c', [switch]$NoPush)
$ErrorActionPreference = 'Stop'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$pck  = 'C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR\WillowGame\CookedPCConsole\Audio_Streaming.pck'
$vg   = "$root\buildtools\vgmstream\vgmstream-cli.exe"
$ff   = "$root\buildtools\msys64\ucrt64\bin\ffmpeg.exe"
$adb  = "$root\buildtools\android-sdk\platform-tools\adb.exe"
$out  = 'E:\bl2vr\music'
if (-not $Offset) { throw 'give -Offset (hex, from BL2VR_LOG_AUDIO lines)' }
$off = [Convert]::ToInt64($Offset.Replace('0x', ''), 16)
New-Item -ItemType Directory -Force $out | Out-Null

$s = [IO.File]::OpenRead($pck)
try {
    $s.Position = $off
    $h = New-Object byte[] 8; [void]$s.Read($h, 0, 8)
    if ([Text.Encoding]::ASCII.GetString($h, 0, 4) -ne 'RIFF') { throw ("no RIFF at 0x{0:x}" -f $off) }
    $len = [BitConverter]::ToUInt32($h, 4) + 8
    $s.Position = $off
    $b = New-Object byte[] $len; [void]$s.Read($b, 0, $len)
} finally { $s.Dispose() }
[IO.File]::WriteAllBytes("$out\menu.wem", $b)
& $vg -o "$out\menu.wav" "$out\menu.wem" | Select-String 'play duration'
& $ff -hide_banner -loglevel error -y -i "$out\menu.wav" -af loudnorm=I=-16:TP=-1.5 -ar 48000 -c:a libvorbis -q:a 5 "$out\launcher-music.ogg"
if (-not (Test-Path "$out\launcher-music.ogg")) { throw 'ffmpeg made no ogg' }
"made $out\launcher-music.ogg ($((Get-Item "$out\launcher-music.ogg").Length) bytes)"
$ErrorActionPreference = 'Continue'                   # adb reports progress on stderr
if (-not $NoPush) { & $adb push "$out\launcher-music.ogg" /sdcard/Borderlands2VR/launcher-music.ogg }
