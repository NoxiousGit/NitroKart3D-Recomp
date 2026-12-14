# NitroKart3D Recomp Builder 1.0

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Noxious-434B56?logo=kofi&logoColor=FF5E5B)](https://ko-fi.com/noxiousdev)

[Français](README.fr.md) · [Licenses and credits](CREDITS.md)

The portable Windows ZIP is about **563 kB**. With an empty cache, the IPA 1.7.7 profile downloads about **1.75 GB** and retains about **3.68 GB** in the cache. The Java/JNI toolchain alone uses about 1.10 GB of downloads and 2.04 GB of cache space.


Download the [Windows Builder 1.0, sources, and optional HD Standard](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/2.0). The Builder translates the supported ARMv6/Thumb executable ahead of time into native ARM64. Gameplay runs through the translated native code and Android compatibility services. The Galaxy S23+ reached approximately 120 frames per second in a measured race segment. The launcher offers widescreen, locally restored icons, and optional HD Standard.

## Run on Windows x64

1. Extract the Windows ZIP to a writable folder. Run `NitroKart3D-Recomp-Builder.exe` from that folder. The application uses .NET Framework 4.8, included with Windows 11 and present on supported Windows 10 releases.
2. Select your authorized local 1.7.7 IPA and click **Build Android APK 2.0**.
3. The Builder automatically detects, downloads and prepares missing dependencies when building. Existing compatible tools and verified downloads are reused. The progress bar shows the current stage and download or extraction progress; interrupted downloads resume when supported. After a failure, verified Ghidra exports and AOT objects are reused after their hashes are checked.
4. Back up the signing folder shown in the log privately. For short installations it is `portable-cache/signing`; for deep installations it is in the short per-installation cache under `%LOCALAPPDATA%\NK3`. Its PKCS#12 keystore and password let you sign Android updates with the same certificate. Copy the folder to the new cache when moving or updating the Builder.

The Builder uses `portable-cache` beside the EXE for short installation paths, or a short per-installation cache under `%LOCALAPPDATA%\NK3` for deeper paths. Existing downloads and signing keys are copied and checked; the originals are preserved. The tool paths are passed to child processes. The cache retains verified downloads for offline repair. A short output path with several GiB available reduces problems with Android tool path lengths.

To update without downloading dependencies again, extract the new archive into the same installation folder and keep the cache and signing key.

The corrected 3.1.1 development candidate successfully generated an APK and ran on a PC outside the development environment, before the visual finish and public 1.0 renumbering.

## HD Standard 2.0

Download `NitroKart3D-HD-Standard-2.0.zip` separately from the [2.0 release](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/2.0). Import it directly in the Android launcher under **HD Pack** → **Import ZIP**. Its SHA-256 is `d97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6`.

## Inputs and profiles

| Profile | Local inputs | Tools provisioned on demand |
| --- | --- | --- |
| Java/JNI `arm64-v8a`, minimum API 28 | `AndroidManifest.xml`, `native.c`, Java sources in `java/` and optional Android resources in `res/`. JNI code links as `libportable.so`. See `fixture/` for an example. | x64 Temurin JDK 25.0.5.1+2, Build-Tools 36.0.0, Android platform 36.1, ARM64 slice of NDK r29 `29.0.14206865`. |
| CMake project, CLI | JSON plan with `version: 1`, `inputs` mapping relative filenames to SHA-256, a shared library `target`, `cmake` (the directory containing `CMakeLists.txt`) and `launcher` (Android plan). `api` is optional. An optional `guest` specifies `image`, `ranges`, `profile` and optionally `frontend` for an accessible, authorized local binary. | Android toolchain, x64 Python 3.13.15, CMake 3.22.1/Ninja and Ghidra 12.2 when `guest` is present. |
| IPA 1.7.7 recompilation | Local IPA with SHA-256 `1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1`, `native-kit/recipe.json`, `native-kit/inputs/` and `native-kit/launcher/sources.tsv`. The profile pins the Mach-O, all 2,192 P-code ranges, AOT results and tools. The native input check rejects encrypted executables. | Android toolchain, Ghidra 12.2, Python 3.13.15 and touchHLE 0.3.0. The included launcher also uses Pillow 12.3.0 and Real-ESRGAN NCNN Vulkan 0.2.5.0. |

The Android 2.0 launcher derives its resources from your local IPA. Its twelve PNGs cover the five legacy and round densities plus adaptive foreground and monochrome layers. The existing Real-ESRGAN recipe takes priority when Vulkan works. If Vulkan inference is unavailable or fails, the Builder resizes the local icon on the CPU with Lanczos and keeps the same margins, densities and adaptive variants. CPU output has different fine detail from the Real-ESRGAN reference. The receipt identifies the method. For a repeatable CPU test, start the Builder with the NITRO_BUILDER_ICON_CPU process variable set to 1. The plan verifies the adaptive XML and background color. The community APK uses `org.nitrokart3d.recomp` and is written to the chosen output folder with a receipt and checksums. Import the same IPA in the launcher on Android.

The Android TSV plan starts with `nitro-launcher<TAB>1` and `dex-sha256<TAB>digest` (or use `nitro-launcher<TAB>2` with `dex-sha256<TAB>auto` for a generic project). Following rows give `java` or `android`, the relative input path and SHA-256, separated by tabs. Keep Android resources under `android/`. For maintainer workflows, `NITRO_BUILDER_AUTHORIZED_RECIPE`, `NITRO_BUILDER_SOURCE_ROOT` and `NITRO_BUILDER_LAUNCHER_PLAN` take absolute paths. A custom 1.7.7 launcher plan remains subject to the pinned DEX.

## Install the APK on Android

1. Copy the generated APK to an **ARM64 device running Android 9 or later**. Open the file and confirm Android’s installation prompt. Depending on the device and the app opening the file, Android may also ask you to allow that source.
2. Start the launcher and import the same compatible IPA. The HD Standard ZIP is optional.
3. Install an update over the existing app. Android checks the application ID, certificate and version code. Use the signing folder from the Builder that produced the installed APK. Keep the existing installation if Android reports a certificate conflict and locate its original signing key. [Android update requirements](https://developer.android.com/google/play/app-updates)

Enjoy smooth gameplay at up to 120 FPS, with optional widescreen support on compatible Android devices.

## Command line

The third argument is the log path. Wait for the Windows process to finish before reading its exit status. Append `--isolated` to a prepare or build command to use only the cache for managed tools.

```powershell
.\NitroKart3D-Recomp-Builder.exe --cli fixture C:\build\fixture.log C:\build\fixture
.\NitroKart3D-Recomp-Builder.exe --cli android-project C:\build\project.log C:\sources\project C:\build\project
.\NitroKart3D-Recomp-Builder.exe --cli cmake-project C:\build\cmake.log C:\sources\plan.json C:\build\cmake
.\NitroKart3D-Recomp-Builder.exe --cli restore-icon C:\build\icon.log C:\local\game.ipa C:\build\icons
.\NitroKart3D-Recomp-Builder.exe --cli apk C:\build\apk.log C:\local\game.ipa C:\build\apk
```

`TOOL_PATH`, `LOCAL` and `CACHE` in the log identify the paths selected by the dependency manager. `NETWORK_BYTES` measures bytes received in that operation, and `PORTABLE_CACHE_BYTES` reports the logical size of the files in the cache at the end. The managed profiles can also detect compatible paths supplied through `JAVA_HOME`, `ANDROID_SDK_ROOT`, `NITRO_BUILDER_NDK`, `NITRO_BUILDER_BUILD_TOOLS`, `NITRO_BUILDER_ANDROID_JAR`, `NITRO_BUILDER_PYTHON`, `NITRO_BUILDER_GHIDRA`, `NITRO_BUILDER_CMAKE_BIN`, `NITRO_BUILDER_REALESRGAN` and `NITRO_BUILDER_TOUCHHLE_ZIP`. The 3.0 plumbing commands `export-ranges`, `native-host` and `runtime-android` still accept explicit tool paths.

## Rebuild the Windows distribution

From the extracted source archive, run `.\Build.ps1 -OutputDirectory C:\build\Builder-1.0`. The Windows x64 .NET Framework compiler builds the EXE. `-StandardZip` can also stage a copy of Standard with the published checksum.

## Support the project

[Ko-fi donations](https://ko-fi.com/noxiousdev) help fund development and maintenance. Donations are optional. Access to the project is the same for everyone, and donations do not include proprietary content.
