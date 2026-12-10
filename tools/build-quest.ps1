# Builds the Quest version: libbl2vr.so (translated exe + translated DLLs + host, arm64) and the APK.
# Output: E:\bl2vr\build-a64\bl2vr-quest.apk   install: adb install -r E:\bl2vr\build-a64\bl2vr-quest.apk
# The APK holds no game files: tools\push-quest.ps1 copies the PC game's folders to
# /sdcard/Borderlands2VR (Binaries\Win64 included: the host loads the exe and DLL images from it).
# Stage 1: no picture yet (DXVK and OpenXR come next); the log shows how far the game gets.
# -Panel: a flat 2D panel app in Quest Home (no VR launch category, no head tracking needed):
#   the D3D11 swapchain (DXVK -> app window) is visible there. Run it with BL2VR_NO_XR=1 in env.txt.
param([string]$Opt = '-O2', [switch]$KeepGoing, [switch]$NoApk, [switch]$Panel)
$ErrorActionPreference = 'Stop'
$root = 'C:\Users\ilove\pvz-wiiu-port'
$sdk  = "$root\buildtools\android-sdk"
$ndk  = "$sdk\ndk\30.0.16248370"
$bt   = "$sdk\build-tools\36.1.0"
$dir  = 'E:\bl2vr\build-a64'
$f    = { param($p) $p -replace '\\','/' }

$gen = @('E:\bl2vr\gen')
foreach ($line in Get-Content "$root\bl2vr\dll-bases.txt") {
  $line = ($line -split '#')[0].Trim()
  if (-not $line) { continue }
  $gen += "E:\bl2vr\dll\$(($line -split '\s+')[0])\gen"
}
$extra = @(Get-ChildItem "$root\bl2vr\host" -Filter '*.c' | ForEach-Object FullName) + "$ndk\sources\android\native_app_glue\android_native_app_glue.c"
# Khronos OpenXR loader (as fgm), into the APK; its headers are copied to host\openxr (already on
# the include path: another -I would change every file's command line and rebuild everything)
$oxr  = "$sdk\openxr\1.1.65"
New-Item -ItemType Directory -Force "$root\bl2vr\host\openxr" | Out-Null
Copy-Item "$oxr\prefab\modules\headers\include\openxr\*.h" "$root\bl2vr\host\openxr\" -Force
$defs = "-I$(& $f "$root\bl2vr\host") -I$(& $f "$ndk\sources\android\native_app_glue")"
# ANativeActivity_onCreate must stay exported (native_app_glue)
$libs = '-u ANativeActivity_onCreate -landroid -llog -lm -ldl -lmediandk -laaudio'   # mediandk: AImageReader (android_main.c)
New-Item -ItemType Directory -Force "$dir\lib\arm64-v8a" | Out-Null
& "$root\bl2vr\tools\build-gen.ps1" -Target a64 -Out "$dir\lib\arm64-v8a\libbl2vr.so" -BuildDir $dir -Extra $extra -Opt $Opt `
  -Gen $gen -Defs $defs -Libs $libs -KeepGoing:$KeepGoing
if ($NoApk) { return }

# ---- APK (no Java code: NativeActivity) ----
$man = "$dir\AndroidManifest.xml"
[IO.File]::WriteAllText($man, @'
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
    package="com.bl2vrport.borderlands2vr" android:versionCode="4" android:versionName="0.4">
  <uses-sdk android:minSdkVersion="29" android:targetSdkVersion="32" />
  <uses-feature android:glEsVersion="0x00030002" android:required="true" />
  <uses-permission android:name="android.permission.READ_EXTERNAL_STORAGE" />
  <uses-permission android:name="android.permission.WRITE_EXTERNAL_STORAGE" />
  <uses-permission android:name="android.permission.MANAGE_EXTERNAL_STORAGE" />
  <!-- launcher "Download from Steam" (SteamDownload.java) -->
  <uses-permission android:name="android.permission.INTERNET" />
  <uses-permission android:name="android.permission.ACCESS_NETWORK_STATE" />
  <uses-permission android:name="android.permission.ACCESS_WIFI_STATE" />
  <uses-permission android:name="android.permission.WAKE_LOCK" />
  <uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
  <uses-permission android:name="org.khronos.openxr.permission.OPENXR" />
  <uses-permission android:name="org.khronos.openxr.permission.OPENXR_SYSTEM" />
  <uses-feature android:name="android.hardware.vr.headtracking" android:required="true" android:version="1" />
  <uses-permission android:name="com.oculus.permission.HAND_TRACKING" />
  <uses-feature android:name="oculus.software.handtracking" android:required="false" />
  <queries>
    <provider android:authorities="org.khronos.openxr.runtime_broker;org.khronos.openxr.system_runtime_broker" />
    <intent><action android:name="org.khronos.openxr.OpenXRRuntimeService" /></intent>
    <intent><action android:name="org.khronos.openxr.OpenXRApiLayerService" /></intent>
  </queries>
  <!-- allowNativeHeapPointerTagging off: Android puts a tag in the top byte of malloc pointers
       (b400...), which x86-64 game code does not expect (canonical addresses only) -->
  <application android:label="Borderlands 2 VR Standalone" android:icon="@mipmap/ic_launcher" android:hasCode="true" android:requestLegacyExternalStorage="true"
      android:extractNativeLibs="true" android:allowNativeHeapPointerTagging="false" android:largeHeap="true">
    <meta-data android:name="com.oculus.supportedDevices" android:value="quest2|questpro|quest3|quest3s" />
    <!--SPLASH-->
    <!-- the launcher (LauncherActivity.java): a flat window in Quest Home; its Launch Game button starts the game -->
    <activity android:name="com.bl2vrport.borderlands2vr.LauncherActivity" android:exported="true"
        android:theme="@android:style/Theme.Material.NoActionBar" android:screenOrientation="landscape">
      <intent-filter>
        <action android:name="android.intent.action.MAIN" />
        <category android:name="android.intent.category.DEFAULT" />
        <category android:name="android.intent.category.LAUNCHER" />
        <category android:name="com.oculus.intent.category.2D" />
      </intent-filter>
    </activity>
    <!-- keeps "Download from Steam" going with the headset off (DownloadService.java) -->
    <service android:name="com.bl2vrport.borderlands2vr.DownloadService" android:exported="false" />
    <profileable android:shell="true" />
    <!-- hybrid app (Meta): the game runs in its own process and is started on the main display
         (LauncherActivity.launch); otherwise it opens as a black rectangle inside the launcher panel -->
    <activity android:name="android.app.NativeActivity" android:exported="true" android:launchMode="singleTask"
        android:process=":vr_process" android:resizeableActivity="false"
        android:screenOrientation="landscape" android:configChanges="orientation|screenSize|keyboard|keyboardHidden|navigation|uiMode|density">
      <meta-data android:name="android.app.lib_name" android:value="bl2vr" />
      <intent-filter>
        <action android:name="android.intent.action.MAIN" />
        <category android:name="android.intent.category.DEFAULT" />
        <category android:name="com.oculus.intent.category.VR" />
        <category android:name="org.khronos.openxr.intent.category.IMMERSIVE_HMD" />
      </intent-filter>
    </activity>
  </application>
</manifest>
'@)
if ($Panel) {
  $t = [IO.File]::ReadAllText($man)
  foreach ($vr in '        <category android:name="com.oculus.intent.category.VR" />',
                  '        <category android:name="org.khronos.openxr.intent.category.IMMERSIVE_HMD" />',
                  '  <uses-feature android:name="android.hardware.vr.headtracking" android:required="true" android:version="1" />') {
    if (-not $t.Contains($vr)) { throw "panel: manifest line not found: $vr" }
    $t = $t.Replace($vr + "`n", '').Replace($vr + "`r`n", '')
  }
  [IO.File]::WriteAllText($man, $t)
}
$unsigned ="$dir\bl2vr-unsigned.apk"; $aligned = "$dir\bl2vr-aligned.apk"; $apk = "$dir\bl2vr-quest.apk"
foreach ($p in $unsigned, $aligned) { if ($p -and $p.StartsWith('E:\bl2vr\build-a64\') -and (Test-Path -LiteralPath $p)) { Remove-Item -LiteralPath $p } }
# launcher Java -> classes.dex; assets (launcher art, Quest loading logo)
$jdk = "$root\buildtools\jdk\bin"
$cls = "$dir\launcher-classes"; $dex = "$dir\launcher-dex"
foreach ($d in $cls, $dex) { if ($d.StartsWith('E:\bl2vr\build-a64\') -and (Test-Path -LiteralPath $d)) { Remove-Item -LiteralPath $d -Recurse -Force } }
New-Item -ItemType Directory -Force $cls, $dex | Out-Null
$java = @(Get-ChildItem "$root\bl2vr\launcher\src" -Recurse -Filter *.java | ForEach-Object FullName)
# "Download from Steam" libraries (tools\fetch-steam-libs.ps1 -> E:\bl2vr\maven): JavaSteam and what it
# needs. okhttp: the Android build (okhttp-android, same classes) instead of okhttp-jvm. AARs: their
# classes.jar; zstd-jni's arm64 native library goes into lib/arm64-v8a.
$mvn = 'E:\bl2vr\maven'
if (-not (Test-Path "$mvn\javasteam-1.8.0.jar")) { throw "missing ${mvn}: run tools\fetch-steam-libs.ps1" }
$aarDir = "$dir\aar"
if ($aarDir.StartsWith('E:\bl2vr\build-a64\') -and (Test-Path -LiteralPath $aarDir)) { Remove-Item -LiteralPath $aarDir -Recurse -Force }
New-Item -ItemType Directory -Force $aarDir | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
$libJars = @(Get-ChildItem $mvn -Filter *.jar | Where-Object { $_.Name -notmatch '^okhttp-jvm-|^javasteam-1\.8\.0\.jar$' } | ForEach-Object FullName)
# JavaSteam saves/loads Steam's file lists unbuffered (minutes on /sdcard): point those two calls at
# launcher ManifestIO.java instead (tools\PatchCall.java). The jar in E:\bl2vr\maven is left as it is.
$jsJar = "$aarDir\javasteam-1.8.0-buffered.jar"
Copy-Item -LiteralPath "$mvn\javasteam-1.8.0.jar" -Destination $jsJar -Force
$jsCls = "$aarDir\jspatch"
New-Item -ItemType Directory -Force "$jsCls\in\dragonbra\javasteam\types" | Out-Null
$jz = [IO.Compression.ZipFile]::OpenRead($jsJar)
foreach ($n in 'DepotManifest.class', 'DepotManifest$Companion.class') {
  [IO.Compression.ZipFileExtensions]::ExtractToFile($jz.GetEntry("in/dragonbra/javasteam/types/$n"), "$jsCls\$n.orig", $true)
}
$jz.Dispose()
$dm = 'in/dragonbra/javasteam/types/DepotManifest'
& "$jdk\java.exe" "$PSScriptRoot\PatchCall.java" "$jsCls\DepotManifest.class.orig" "$jsCls\in\dragonbra\javasteam\types\DepotManifest.class" `
    saveToFile $dm serialize '(Ljava/io/OutputStream;)V' `
    com/bl2vrport/borderlands2vr/ManifestIO serialize "(L$dm;Ljava/io/OutputStream;)V"
if ($LASTEXITCODE -ne 0) { throw 'PatchCall failed (saveToFile)' }
& "$jdk\java.exe" "$PSScriptRoot\PatchCall.java" "$jsCls\DepotManifest`$Companion.class.orig" "$jsCls\in\dragonbra\javasteam\types\DepotManifest`$Companion.class" `
    loadFromFile "$dm`$Companion" deserialize "(Ljava/io/InputStream;)L$dm;" `
    com/bl2vrport/borderlands2vr/ManifestIO deserialize "(L$dm`$Companion;Ljava/io/InputStream;)L$dm;"
if ($LASTEXITCODE -ne 0) { throw 'PatchCall failed (loadFromFile)' }
& "$jdk\jar.exe" uf $jsJar -C $jsCls in
if ($LASTEXITCODE -ne 0) { throw 'jar update failed (javasteam)' }
$libJars += $jsJar
foreach ($aar in Get-ChildItem $mvn -Filter *.aar) {
  $z = [IO.Compression.ZipFile]::OpenRead($aar.FullName)
  foreach ($e in $z.Entries) {
    if ($e.FullName -eq 'classes.jar') {
      $j = "$aarDir\$($aar.BaseName).jar"; [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $j, $true); $libJars += $j
    } elseif ($e.FullName -like 'jni/arm64-v8a/*.so') {
      [IO.Compression.ZipFileExtensions]::ExtractToFile($e, "$dir\lib\arm64-v8a\$($e.Name)", $true)
    }
  }
  $z.Dispose()
}
# the libraries' resource files (META-INF/services etc.) go to the APK's root, as Gradle would put them
$resDir = "$aarDir\javares"
New-Item -ItemType Directory -Force $resDir | Out-Null
foreach ($j in $libJars) {
  $z = [IO.Compression.ZipFile]::OpenRead($j)
  foreach ($e in $z.Entries) {
    $n = $e.FullName
    if ($n.EndsWith('/') -or $n.EndsWith('.class') -or $n -match '^META-INF/(MANIFEST\.MF|.*\.(SF|RSA|DSA|EC)|versions/|maven/|proguard/|com\.android\.tools/|LICENSE|NOTICE)' -or $n -match 'module-info') { continue }
    $t = Join-Path $resDir ($n -replace '/', '\')
    New-Item -ItemType Directory -Force (Split-Path $t) | Out-Null
    if ($n -like 'META-INF/services/*' -and (Test-Path -LiteralPath $t)) {      # merge service lists
      [IO.File]::AppendAllText($t, "`n" + (New-Object IO.StreamReader($e.Open())).ReadToEnd())
    } else { [IO.Compression.ZipFileExtensions]::ExtractToFile($e, $t, $true) }
  }
  $z.Dispose()
}
& "$jdk\javac.exe" -encoding UTF-8 --release 11 -nowarn -XDsuppressNotes -classpath ("$sdk\platforms\android-34\android.jar;" + ($libJars -join ';')) -d $cls @java
if ($LASTEXITCODE -ne 0) { throw 'javac failed' }
$classes = @(Get-ChildItem $cls -Recurse -Filter *.class | ForEach-Object FullName)
$env:JAVA_HOME = "$root\buildtools\jdk"
# several dex files (the libraries are far over 64K methods): classes.dex, classes2.dex, ...
& "$bt\d8.bat" --release --min-api 29 --lib "$sdk\platforms\android-34\android.jar" --output $dex @classes @libJars 2>&1 |
  Where-Object { "$_" -notmatch '^Warning|Missing class|is defined multiple|Type .* was not found|^\s*$' } | ForEach-Object { Write-Host "d8: $_" }
if (-not (Test-Path "$dex\classes.dex")) { throw 'd8 failed' }
$assets = "$root\bl2vr\launcher\assets"
# Quest loading logo: the system shows assets/vr_splash.png while the game starts (com.oculus.ossplash)
$t2 = [IO.File]::ReadAllText($man)
$splash = if (Test-Path "$assets\vr_splash.png") { '<meta-data android:name="com.oculus.ossplash" android:value="true" />
    <meta-data android:name="com.oculus.ossplash.background" android:value="black" />' } else { '' }
[IO.File]::WriteAllText($man, $t2.Replace('<!--SPLASH-->', $splash))
# app icon (tools\make-icon.ps1 -> launcher\res\mipmap-*)
$resz = "$dir\launcher-res.zip"
if ($resz.StartsWith('E:\bl2vr\build-a64\') -and (Test-Path -LiteralPath $resz)) { Remove-Item -LiteralPath $resz }
& "$bt\aapt2.exe" compile --dir "$root\bl2vr\launcher\res" -o $resz
if ($LASTEXITCODE -ne 0) { throw 'aapt2 compile (icon) failed' }
# the public repo has no launcher art (Gearbox key art): the launcher then shows a plain background
$assetArgs = if (Test-Path -LiteralPath $assets) { @('-A', $assets) } else { @() }
& "$bt\aapt2.exe" link -o $unsigned --manifest $man -I "$sdk\platforms\android-34\android.jar" @assetArgs $resz
if ($LASTEXITCODE -ne 0) { throw 'aapt2 link failed' }
Push-Location $dir
# DXVK (tools\build-dxvk.ps1): the game's d3d11.dll / dxgi.dll (host\native_android.c)
foreach ($so in 'E:\bl2vr\dxvk-a64\src\d3d11\libdxvk_d3d11.so', 'E:\bl2vr\dxvk-a64\src\dxgi\libdxvk_dxgi.so') {
  if (-not (Test-Path $so)) { Pop-Location; throw "missing ${so}: run tools\build-dxvk.ps1" }
  Copy-Item $so "$dir\lib\arm64-v8a\" -Force
}
Copy-Item -LiteralPath "$oxr\jni\arm64-v8a\libopenxr_loader.so" -Destination "$dir\lib\arm64-v8a\libopenxr_loader.so" -Force
# launcher music on the headset (tools\build-wemdec.ps1: vgmstream + libvorbis, launcher\jni\wemdec.c)
if (-not (Test-Path 'E:\bl2vr\wemdec\libwemdec.so')) { Pop-Location; throw 'missing libwemdec.so: run tools\build-wemdec.ps1' }
Copy-Item -LiteralPath 'E:\bl2vr\wemdec\libwemdec.so' -Destination "$dir\lib\arm64-v8a\libwemdec.so" -Force
$dexNames = @()
foreach ($dx in Get-ChildItem $dex -Filter 'classes*.dex') { Copy-Item $dx.FullName "$dir\$($dx.Name)" -Force; $dexNames += $dx.Name }
$zstdSo = @(Get-ChildItem "$dir\lib\arm64-v8a" -Filter 'libzstd-jni*.so' | ForEach-Object { "lib/arm64-v8a/$($_.Name)" })
& "$root\buildtools\jdk\bin\jar.exe" uf $unsigned @dexNames lib/arm64-v8a/libbl2vr.so lib/arm64-v8a/libdxvk_d3d11.so lib/arm64-v8a/libdxvk_dxgi.so lib/arm64-v8a/libopenxr_loader.so lib/arm64-v8a/libwemdec.so @zstdSo -C $resDir . 2>$null
if ($LASTEXITCODE -ne 0) { Pop-Location; throw 'adding the native libraries failed' }
Pop-Location
& "$bt\zipalign.exe" -f -p 4 $unsigned $aligned
if ($LASTEXITCODE -ne 0) { throw 'zipalign failed' }
# debug key (made once, kept beside the build)
$ks = 'E:\bl2vr\bl2vr-debug.keystore'
if (-not (Test-Path $ks)) {
  $ErrorActionPreference = 'Continue'   # keytool reports progress on stderr
  & "$root\buildtools\jdk\bin\keytool.exe" -genkeypair -keystore $ks -storepass android -keypass android -alias bl2vr `
    -keyalg RSA -keysize 2048 -validity 10000 -dname 'CN=bl2vr port debug' 2>&1 | Out-Null
  $ErrorActionPreference = 'Stop'
  if (-not (Test-Path $ks)) { throw 'keytool failed' }
}
$env:JAVA_HOME = "$root\buildtools\jdk"
& "$bt\apksigner.bat" sign --ks $ks --ks-pass pass:android --key-pass pass:android --out $apk $aligned
if ($LASTEXITCODE -ne 0) { throw 'apksigner failed' }
Write-Host "built $apk"
