# Imports Borderlands2VR.exe into the Ghidra project E:\bl2vr\ghidra (project BL2VR) and runs
# auto-analysis. Reads the user's exe in place (Ghidra copies it into the project, the game
# folder is never written). Takes hours for the 21.7 MB .text; log: E:\bl2vr\ghidra\analyze.log
$ErrorActionPreference = 'Stop'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$exe = 'C:\Program Files (x86)\Steam\steamapps\common\Borderlands 2 VR\Binaries\Win64\Borderlands2VR.exe'
$env:JAVA_HOME = "$root\buildtools\jdk"
$env:GHIDRA_HEADLESS_MAXMEM = '10G'
$gh = "$root\buildtools\ghidra\support\analyzeHeadless.bat"
New-Item -ItemType Directory -Force E:\bl2vr\ghidra, E:\bl2vr\in | Out-Null
# analyzeHeadless.bat breaks on the "(x86)" in the Steam path: import a copy instead
Copy-Item -LiteralPath $exe -Destination E:\bl2vr\in\Borderlands2VR.exe -Force
& $gh E:\bl2vr\ghidra BL2VR -import E:\bl2vr\in\Borderlands2VR.exe -overwrite *> E:\bl2vr\ghidra\analyze.log
Select-String -Path E:\bl2vr\ghidra\analyze.log -Pattern 'Import succeeded|ANALYZING|Analysis time|ERROR|Exception' | ForEach-Object Line
