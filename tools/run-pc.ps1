# Runs the PC test host on the user's game folder (read only; writes go to
# %LOCALAPPDATA%\bl2vr-port) and prints how far it got: the host's last lines (eh / FATAL /
# crash report) and the tail of UE3's Launch.log.
#   -Native   run the ORIGINAL game code with the same shims (reference run, see NOTES.md)
#   -Seconds  stop it after this long (default 90)
#   -Shots    "120,600": save the OpenVR eye images of those frames to E:\bl2vr\shots
# -GameArgs: extra game arguments put before -log (e.g. a map name: -GameArgs Glacial_P)
param([switch]$Native, [int]$Seconds = 90, [int]$Lines = 14, [string]$Out = "", [string]$Shots = "", [string]$GameArgs = "")
$env:BL2VR_SHOT_FRAMES = $Shots
$ErrorActionPreference = 'Continue'
$game = 'C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR'
$exe = 'E:\bl2vr\build-x64\bl2vr.exe'
if (-not $Out) { $Out = "E:\bl2vr\run-" + ($(if ($Native) { 'native' } else { 'trans' })) + ".txt" }
$env:BL2VR_ARGS = ("$GameArgs -log -forcelogflush").Trim()
$a = @("`"$game`"")
if ($Native) { $a = @('--native') + $a }
$p = Start-Process $exe -ArgumentList $a -RedirectStandardError $Out -RedirectStandardOutput "$Out.out" -PassThru
if (-not $p.WaitForExit($Seconds * 1000)) { $p.Kill(); "still running after $Seconds s (stopped)" } else { "exit code $($p.ExitCode)" }
$l = Get-Content $Out
$i = ($l | Select-String 'HOST CRASH|FATAL' | Select-Object -First 1).LineNumber
if ($i) { $l[[math]::Max(0, $i - $Lines)..([math]::Min($l.Count - 1, $i + 3))] } else { $l | Select-Object -Last $Lines }
'--- Launch.log'
Get-Content "$env:LOCALAPPDATA\bl2vr-port\Borderlands 2 VR\WillowGame\Logs\Launch.log" -Tail 10 -ErrorAction SilentlyContinue
