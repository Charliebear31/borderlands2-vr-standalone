# Translates the game's own x64 DLLs (PhysX 2.8, APEX) the same way as the exe.
# Every DLL prefers 0x180000000, so each gets a fixed slot (dll-bases.txt) and is rebased in
# Ghidra before analysis; the loader maps it at that slot and applies its relocations.
# Output per DLL: E:\bl2vr\dll\<name>\{funcs.tsv, indirect.tsv, pcode\, gen\} with table gt_<name>.
# usage: dlls.ps1 [-Only PhysXCore64,...]
param([string[]]$Only = @())
$ErrorActionPreference = 'Continue'   # Windows PowerShell 5.1 turns Ghidra's stderr into errors
$root = 'C:\Users\ilove\pvz-wiiu-port'
$game = 'C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR\Binaries\Win64'
$env:JAVA_HOME = "$root\buildtools\jdk"
$env:GHIDRA_HEADLESS_MAXMEM = '8G'
$gh = "$root\buildtools\ghidra\support\analyzeHeadless.bat"
$py = "$root\buildtools\msys64\ucrt64\bin\python.exe"
# one script folder (analyzeHeadless.bat splits -scriptPath at ';')
$sp = 'E:\bl2vr\scripts'
New-Item -ItemType Directory -Force $sp, E:\bl2vr\in, E:\bl2vr\ghidra-dll | Out-Null
Copy-Item "$root\fgm\tools\ghidra\*.java", "$root\bl2vr\tools\ghidra\*.java" $sp -Force
foreach ($line in Get-Content "$root\bl2vr\dll-bases.txt") {
  $line = ($line -split '#')[0].Trim()
  if (-not $line) { continue }
  $name, $base = $line -split '\s+'
  if ($Only.Count -and $Only -notcontains $name) { continue }
  $out = "E:\bl2vr\dll\$name"
  New-Item -ItemType Directory -Force "$out\pcode" | Out-Null
  Copy-Item -LiteralPath "$game\$name.dll" -Destination "E:\bl2vr\in\$name.dll" -Force
  $t0 = Get-Date
  & $gh E:\bl2vr\ghidra-dll $name -import "E:\bl2vr\in\$name.dll" -overwrite -scriptPath $sp `
    -preScript "$sp\Rebase.java" $base `
    -postScript "$sp\RecoverFuncs64.java" "$out\recover.txt" 0x180000000 `
    -postScript "$sp\ResolveSwitches64.java" "$out\switches.txt" `
    -postScript "$sp\FixCallTargets.java" `
    -postScript "$sp\ExportFuncs.java" $out -postScript "$sp\DumpUnresolved.java" $out -postScript "$sp\ExportPcode.java" "$out\pcode" *> "$out\ghidra.log"
  $lines = Select-String -Path "$out\ghidra.log" -Pattern 'rebased|recovered|switches resolved|functions=|SCRIPT ERROR|Exception' | ForEach-Object Line
  "== $name at $base ($([int]((Get-Date) - $t0).TotalSeconds) s)"; $lines
  if (Select-String -Path "$out\ghidra.log" -Pattern 'SCRIPT ERROR|ScriptLoadException' -Quiet) { "  Ghidra failed, skipped"; continue }
  & $py "$root\bl2vr\tools\pc2c64.py" "$out\pcode" "$out\funcs.tsv" "$out\indirect.tsv" "$out\gen" --table "gt_$name" --reloc "E:\bl2vr\in\$name.dll" $base 2>&1 | Select-Object -Last 5
}
