# Nitro Kart 3D Recomp 2.2.1 · Builder 1.1.8

[Français](INSTALL.fr.md) · [Home](README.md) · [Changes](CHANGELOG.md)

## Installation

1. Download the [Windows x64 Builder](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/download/builder-1.1.8/NitroKart3D-Recomp-Builder-1.1.8-Windows-x64.zip). Compare the output of `Get-FileHash .\NitroKart3D-Recomp-Builder-1.1.8-Windows-x64.zip` with [SHA256SUMS.txt](SHA256SUMS.txt).
2. Extract the ZIP into a short, writable path. Run `NitroKart3D-Recomp-Builder.exe`. Allow several GB for dependencies downloaded on first use.
3. Select your compatible 1.7.7 IPA and a new output folder. Install the generated APK on Android 9 or later, ARM64, then import the same IPA in the launcher.
4. To use the optional pack, import its ZIP without extracting it. [HD Standard 2.0](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/download/2.0/NitroKart3D-HD-Standard-2.0.zip) remains compatible. If you already use it, keep it installed. It provides textures and does not include the private replacement models.

## Updating an existing installation

Before building, back up your Builder cache, especially the `signing` directory with its key and password. Reuse the same cache and key. If you moved the Builder, check the cache path before starting. Install the update over the existing game. If Android refuses the update, check your signing key and application ID. Keep the existing installation and its data.
