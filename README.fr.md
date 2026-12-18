# Crash Bandicoot Nitro Kart 3D Recomp · 2.0

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Noxious-434B56?logo=kofi&logoColor=FF5E5B)](https://ko-fi.com/noxiousdev)

[![Android ARM64](https://img.shields.io/badge/Android-ARM64-3DDC84)](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/builder-1.1.1) [![Builder](https://img.shields.io/badge/Builder-1.1.1-blue)](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/builder-1.1.1)

[English](README.md) · [Windows x64](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/builder-1.1.1) · [Installation](INSTALL.fr.md) · [Mises à jour](UPDATE.fr.md) · [SHA-256](SHA256SUMS.txt) · [Crédits](CREDITS.md) · [License](LICENSE)

## ARM64 natif sur Android

Le Builder portable Windows x64 recompile statiquement votre IPA 1.7.7 compatible pour Android ARM64 et signe l’APK localement. Utilisez votre propre exemplaire obtenu légalement. Aucun jeu, APK prêt à installer ou secret de signature fourni.

Le Builder 1.1.1 intègre Living Launcher LL06 et centre Jouer parmi les réglages lorsque la place le permet. Le jeu 2.0 conserve son moteur natif et ses règles.

## Living Launcher

Quatre karts tournent autour du logo sur fond de damier. Touchez un pilote pour lui donner un turbo et le voir tenter un dépassement.

Après import, la scène vise 60 FPS. Sur écran compatible, une interaction demande jusqu’à 120 FPS pendant le geste et trois secondes après, puis la cadence redescend progressivement. Après 30 secondes sans interaction, la cible passe à 30 FPS. La scène s’arrête en arrière-plan, écran éteint et pendant la partie. Android, l’économie d’énergie et les limites thermiques peuvent réduire la cadence. Le plein écran élargi et la fréquence du jeu se règlent séparément.

Le launcher Android affiche les commandes en français.

Une introduction noire a été observée sur émulateur. Le comportement peut différer sur téléphone.

## Installation

1. Contrôlez le ZIP avec SHA256SUMS.txt puis extrayez toute l’archive dans un dossier accessible en écriture.
2. Lancez `NitroKart3D-Recomp-Builder.exe` en anglais ou en français. Choisissez l’IPA 1.7.7 et la destination. Les outils manquants peuvent être téléchargés à la première utilisation. Prévoyez plusieurs Go pour le cache réutilisable.
3. Installez l’APK signé localement sur Android ARM64, puis importez le même IPA dans le launcher.
4. Importez séparément le pack facultatif HD Standard 2.0 depuis la page des versions du projet. Aucun pack Complete dans le kit communautaire.

Sauvegardez en privé le répertoire de signature et son mot de passe. Conservez le cache et réutilisez la même clé avant de construire. Android exige le même identifiant, un certificat compatible et un code de version compatible. En cas de refus, conservez l’installation existante sans désinstaller ni effacer le stockage. La version du jeu, les sauvegardes et la recette HD gardent leur format. Une autre clé ne permet pas la mise à jour.

Projet communautaire non officiel. Les droits du jeu appartiennent à leurs titulaires respectifs.
