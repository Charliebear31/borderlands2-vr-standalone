# FFmpeg 7.1 (E:\bl2vr\src\ffmpeg-dl\ffmpeg-7.1, from ffmpeg.org/releases) cut down to the Bink 1
# demuxer + video/audio decoders, static, for the Quest (aarch64 Android 29) -> E:\bl2vr\ffmpeg-a64
# (include\, lib\libavformat.a libavcodec.a libavutil.a). build-quest.ps1 links them when present.
$ErrorActionPreference = 'Stop'
$root   = 'C:\Users\ilove\pvz-wiiu-port'
$src    = 'E:\bl2vr\src\ffmpeg-dl\ffmpeg-7.1'
$out    = 'E:\bl2vr\ffmpeg-a64'
$bdir   = 'E:\bl2vr\ffmpeg-a64-build'
$ndkbin = "$root\buildtools\android-sdk\ndk\30.0.16248370\toolchains\llvm\prebuilt\windows-x86_64\bin"
$bash   = "$root\buildtools\msys64\usr\bin\bash.exe"
function To-Msys($p) { '/' + $p.Substring(0,1).ToLower() + ($p.Substring(2) -replace '\\','/') }
New-Item -ItemType Directory -Force $bdir | Out-Null
$cfg = @"
set -e
export PATH=/usr/bin:`$PATH
cd '$(To-Msys $bdir)'
if [ ! -f config.h ]; then
'$(To-Msys $src)/configure' --prefix='$(To-Msys $out)' \
  --target-os=android --arch=aarch64 --enable-cross-compile \
  --cc='$(To-Msys $ndkbin)/clang.exe' --cxx='$(To-Msys $ndkbin)/clang++.exe' \
  --ar='$(To-Msys $ndkbin)/llvm-ar.exe' --nm='$(To-Msys $ndkbin)/llvm-nm.exe' \
  --ranlib='$(To-Msys $ndkbin)/llvm-ranlib.exe' --strip='$(To-Msys $ndkbin)/llvm-strip.exe' \
  --extra-cflags='--target=aarch64-linux-android29 -fPIC -O2' --extra-ldflags='--target=aarch64-linux-android29' \
  --enable-static --disable-shared --enable-pic --disable-programs --disable-doc \
  --disable-everything --disable-avdevice --disable-swscale --disable-swresample --disable-avfilter \
  --disable-network --disable-autodetect --disable-iconv --disable-zlib \
  --enable-decoder=bink,binkaudio_rdft,binkaudio_dct --enable-demuxer=bink --enable-protocol=file
fi
make -j8
make install
"@
[IO.File]::WriteAllText("$bdir\build.sh", $cfg.Replace("`r`n", "`n"))
$ErrorActionPreference = 'Continue'      # compiler warnings arrive on stderr
& $bash -lc "bash '$(To-Msys $bdir)/build.sh'" 2>&1 | Where-Object { "$_" -match 'error|INSTALL|^make' } | Select-Object -Last 20 | ForEach-Object { "$_" }
$ErrorActionPreference = 'Stop'
if ($LASTEXITCODE) { throw "ffmpeg build failed ($LASTEXITCODE)" }
Get-ChildItem "$out\lib\*.a" | ForEach-Object { "built $($_.FullName)" }
