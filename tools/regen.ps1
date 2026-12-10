# Re-exports everything from the Ghidra project E:\bl2vr\ghidra (BL2VR) and regenerates E:\bl2vr\gen.
# usage: regen.ps1 [-Scripts RecoverFuncs64.java,...]   (Ghidra scripts that modify the project, run first)
param([string[]]$Scripts = @())
# not 'Stop': Windows PowerShell 5.1 turns Ghidra's stderr lines into terminating errors
$ErrorActionPreference = 'Continue'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$env:JAVA_HOME = "$root\buildtools\jdk"
$env:GHIDRA_HEADLESS_MAXMEM = '10G'
$gh = "$root\buildtools\ghidra\support\analyzeHeadless.bat"
$fsp = "$root\fgm\tools\ghidra"
$bsp = "$root\bl2vr\tools\ghidra"
$py = "$root\buildtools\msys64\ucrt64\bin\python.exe"
foreach ($s in $Scripts) {
  $sargs = @()
  if ($s -eq 'RecoverFuncs64.java') { $sargs = @('E:\bl2vr\recover.txt') }
  if ($s -eq 'ResolveSwitches64.java') { $sargs = @('E:\bl2vr\switches.txt') }
  # one folder only: analyzeHeadless.bat splits arguments at ';'
  $d = if (Test-Path "$bsp\$s") { $bsp } else { $fsp }
  & $gh E:\bl2vr\ghidra BL2VR -process Borderlands2VR.exe -noanalysis -scriptPath $d -postScript "$d\$s" @sargs *> "E:\bl2vr\ghidra\$s.log"
  Select-String -Path "E:\bl2vr\ghidra\$s.log" -Pattern "$s>|ERROR|Exception" | ForEach-Object Line
  if (Select-String -Path "E:\bl2vr\ghidra\$s.log" -Pattern 'SCRIPT ERROR|ScriptLoadException' -Quiet) { Write-Output "$s failed, nothing exported"; exit 1 }
}
& $gh E:\bl2vr\ghidra BL2VR -process Borderlands2VR.exe -noanalysis -readOnly -scriptPath $fsp -postScript ExportFuncs.java E:\bl2vr -postScript DumpUnresolved.java E:\bl2vr -postScript ExportPcode.java E:\bl2vr\pcode *> E:\bl2vr\ghidra\export.log
Select-String -Path E:\bl2vr\ghidra\export.log -Pattern 'functions=|ERROR|Exception' | ForEach-Object Line
& $py "$root\bl2vr\tools\pc2c64.py" E:\bl2vr\pcode E:\bl2vr\funcs.tsv E:\bl2vr\indirect.tsv E:\bl2vr\gen
