# Nitro Kart 3D Recomp

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Noxious-434B56?logo=kofi&logoColor=FF5E5B)](https://ko-fi.com/noxiousdev)

[Français](README.fr.md) · [Builder 1.1.8](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/builder-1.1.8) · [Installation](INSTALL.md) · [Crédits / Credits](CREDITS.md) · [Licence / License](LICENSE)

*Leave a Star if you like this project* 🤩

Native Android ARM64 static recompilation of Nitro Kart 3D. The portable Windows x64 Builder generates and signs the APK locally from your compatible IPA.

Living Launcher LL06 with four interactive karts, widescreen support and optional high refresh presentation. Game version 2.2.1.

[What’s new in 2.2.1](CHANGELOG.md)

## Installation

1. Download the [Windows x64 Builder and sources](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/builder-1.1.8), then verify [SHA256SUMS.txt](SHA256SUMS.txt).
2. Fully extract the archive and run `NitroKart3D-Recomp-Builder.exe`.
3. Select the 1.7.7 IPA and an output directory. The Builder prepares missing dependencies.
4. Install the generated APK on Android 9+ ARM64, then import the same IPA in the launcher.

Keep the cache, signing directory and password for updates. Android requires the same key to update an existing installation while preserving its data.

## HD

[HD Standard 2.0](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/download/2.0/NitroKart3D-HD-Standard-2.0.zip) remains compatible. If you already use it, keep it installed. It provides textures and does not include the private replacement models.

## Compatibility

Available refresh rates depend on the display and driver. Launcher animation stops during gameplay and backgrounding. The intro can remain black on an emulator.

Recompilation and Builder sources are available in [Builder](Builder). No game files or signing key are supplied. Unofficial community project. Original game rights belong to their respective holders.
