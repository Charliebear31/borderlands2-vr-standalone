# Third-party code

| Path | Project | License |
|---|---|---|
| `dxvk/` (changed DXVK files) and the DXVK libraries in the APK | [DXVK](https://github.com/doitsujin/dxvk) | zlib/libpng |
| `host/openxr/` (headers) and `libopenxr_loader.so` in the APK | [Khronos OpenXR SDK](https://github.com/KhronosGroup/OpenXR-SDK) | Apache-2.0 |
| `android_native_app_glue.c` (compiled in from the NDK) | Android NDK | Apache-2.0 |
| Launcher "Download from Steam" (in the APK; fetched by `tools/fetch-steam-libs.ps1`) | [JavaSteam](https://github.com/Longi94/JavaSteam) 1.8.0 + depot downloader | MIT |
| | Kotlin stdlib, kotlinx-coroutines, kotlinx-serialization, kotlinx-io, Ktor, OkHttp, Okio, Apache Commons Lang, JetBrains annotations | Apache-2.0 |
| | Protocol Buffers (Java) | BSD-3-Clause |
| | zstd-jni | BSD-2-Clause |
| | XZ for Java | 0BSD / public domain |
| | SpongyCastle, SLF4J API, Nayuki QR Code generator | MIT |

The files under `dxvk/` are modified versions of DXVK sources. The zlib license notice applies to them:

> This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held liable for any damages arising from the use of this software.
> Permission is granted to anyone to use this software for any purpose, including commercial applications, and to alter it and redistribute it freely, subject to the following restrictions:
> 1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If you use this software in a product, an acknowledgment in the product documentation would be appreciated but is not required.
> 2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
> 3. This notice may not be removed or altered from any source distribution.

## Not included

- **Game files:** Borderlands 2 VR (exe, DLLs, data, art, audio) is © Gearbox Software / 2K. None of it is in this repository. Players copy their own files to the headset.
- **App icon:** the icon redraws the "VR" badge from the game's own icon.
