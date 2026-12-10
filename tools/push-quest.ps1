# Copy the game's data folders to the Quest: /sdcard/Borderlands2VR/{Engine,WillowGame,DLC}.
# Reads the user's Steam folder, never writes to it. Log: E:\bl2vr\push-quest.log
# Binaries: the host loads Borderlands2VR.exe and the translated DLLs' images from Binaries\Win64
# Gearbox: tiny, but Gearbox\Config\GearboxEngine.ini is read at startup (missing = fatal appError)
param([string[]]$Folders = @('Binaries', 'Gearbox', 'Engine', 'WillowGame', 'DLC'))
$adb = 'C:\Users\ilove\pvz-wiiu-port\buildtools\android-sdk\platform-tools\adb.exe'
$game = 'C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR'
$log = 'E:\bl2vr\push-quest.log'
& $adb shell mkdir -p /sdcard/Borderlands2VR
foreach ($f in $Folders) {
    $src = Join-Path $game $f
    if (-not (Test-Path $src)) { "missing $src" | Tee-Object -FilePath $log -Append; continue }
    "push $f $(Get-Date -Format T)" | Tee-Object -FilePath $log -Append
    # adb prints its summary on stderr; cmd joins the streams so PowerShell 5.1 does not wrap it as an error
    cmd /c "`"$adb`" push `"$src`" /sdcard/Borderlands2VR/ 2>&1" | Select-Object -Last 2 | Tee-Object -FilePath $log -Append
}
& $adb shell du -sh /sdcard/Borderlands2VR | Tee-Object -FilePath $log -Append
"done $(Get-Date -Format T)" | Tee-Object -FilePath $log -Append
