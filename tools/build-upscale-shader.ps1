# host\upscale.vert + upscale.frag -> host\upscale_spv.h (SPIR-V words as C arrays), with the NDK's glslc.
$ErrorActionPreference = 'Stop'
$root  = 'C:\Users\ilove\pvz-wiiu-port'
$glslc = "$root\buildtools\android-sdk\ndk\30.0.16248370\shader-tools\windows-x86_64\glslc.exe"
$hdr   = "$root\bl2vr\host\upscale_spv.h"
$sb = New-Object Text.StringBuilder
[void]$sb.AppendLine('/* made by tools\build-upscale-shader.ps1 from upscale.vert / upscale.frag: do not edit */')
foreach ($st in 'vert', 'frag') {
    $spv = "E:\bl2vr\upscale.$st.spv"
    & $glslc -O --target-env=vulkan1.1 -o $spv "$root\bl2vr\host\upscale.$st"
    if ($LASTEXITCODE -ne 0) { throw "glslc failed on upscale.$st" }
    $b = [IO.File]::ReadAllBytes($spv)
    [void]$sb.AppendLine("static const uint32_t upscale_${st}_spv[] = {")
    for ($i = 0; $i -lt $b.Length; $i += 4) {
        [void]$sb.Append(('0x{0:x8},' -f [BitConverter]::ToUInt32($b, $i)))
        if ((($i / 4) % 8) -eq 7) { [void]$sb.AppendLine() }
    }
    [void]$sb.AppendLine('};')
}
[IO.File]::WriteAllText($hdr, $sb.ToString())
"made $hdr"
