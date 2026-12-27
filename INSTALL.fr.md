# Nitro Kart 3D Recomp 2.2.1 · Builder 1.1.8

[English](INSTALL.md) · [Accueil](README.fr.md) · [Nouveautés](CHANGELOG.fr.md)

## Installation

1. Téléchargez le [Builder Windows x64](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/download/builder-1.1.8/NitroKart3D-Recomp-Builder-1.1.8-Windows-x64.zip). Comparez le résultat de `Get-FileHash .\NitroKart3D-Recomp-Builder-1.1.8-Windows-x64.zip` avec [SHA256SUMS.txt](SHA256SUMS.txt).
2. Extrayez le ZIP dans un chemin court accessible en écriture. Lancez `NitroKart3D-Recomp-Builder.exe`. Prévoyez plusieurs Go pour les dépendances téléchargées au premier lancement.
3. Sélectionnez votre IPA compatible 1.7.7 et un nouveau dossier de sortie. Installez l’APK généré sur Android 9 ou plus récent, ARM64, puis importez la même IPA dans le launcher.
4. Pour activer le pack facultatif, importez son ZIP sans le décompresser. Le [pack HD Standard 2.0](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/download/2.0/NitroKart3D-HD-Standard-2.0.zip) reste compatible. Si vous l’utilisez déjà, conservez-le. Il fournit des textures et ne contient pas les modèles de remplacement privés.

## Mettre à jour une installation existante

Avant de générer l’APK, sauvegardez le cache du Builder, en particulier le dossier `signing` avec sa clé et son mot de passe. Réutilisez le même cache et la même clé. Si vous avez déplacé le Builder, vérifiez le chemin du cache avant de commencer. Installez la mise à jour par-dessus le jeu existant. Si Android la refuse, vérifiez la clé et l’identifiant de l’application. Conservez l’installation et ses données.
