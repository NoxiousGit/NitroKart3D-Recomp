# NitroKart3D Recomp Builder 3.1

[English](README.md) · [Licences et crédits](CREDITS.md)

Le ZIP Windows portable pèse environ **561 Ko**. Avec un cache vierge, le profil 1.7.7 télécharge environ **1,75 Go** et conserve environ **3,68 Go** dans le cache. La chaîne Java/JNI seule utilise environ 1,10 Go de téléchargement et 2,04 Go de cache.


Téléchargez le [Builder Windows 3.1, ses sources et HD Standard facultatif](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/2.0). Le Builder traduit à l’avance l’exécutable ARMv6/Thumb pris en charge en ARM64 natif. Le jeu utilise ce code traduit et des services de compatibilité Android. Sur Galaxy S23+, un segment de course a atteint environ 120 images par seconde. Le launcher propose le plein écran élargi, l’icône restaurée localement et le Standard facultatif.

## Démarrage sur Windows x64

1. Extrayez le ZIP Windows dans un dossier où vous pouvez écrire. Lancez `NitroKart3D-Recomp-Builder.exe` depuis ce dossier. Le programme utilise .NET Framework 4.8, fourni sur Windows 11 et présent sur les versions prises en charge de Windows 10.
2. Pour un projet Java/JNI, utilisez **Compiler un projet Android…** et sélectionnez le dossier des sources. Pour la recompilation 1.7.7, sélectionnez votre IPA locale autorisée et cliquez sur **Générer l’APK 1.7.7**.
3. **Préparer les dépendances** installe la chaîne Java/JNI si le champ IPA est vide et ajoute les dépendances 1.7.7 lorsqu’il est renseigné. Vous pouvez aussi laisser la compilation lancer la préparation. Les archives proviennent des éditeurs et sont vérifiées par SHA-256 avant extraction. La barre affiche les octets du téléchargement ou de l’extraction en cours, puis les étapes du build. En cas d’interruption, relancez la même opération. Si le serveur accepte les plages HTTP, le téléchargement reprend à partir du `.part`.
4. Conservez une copie privée de `portable-cache/signing`. Le fichier PKCS#12 et son mot de passe permettent de signer les mises à jour Android avec le même certificat. Utilisez ce dossier dans le cache de la nouvelle distribution si vous déplacez ou mettez à jour le Builder.

Le Builder détecte les installations compatibles et initialise les outils manquants dans `portable-cache`, à côté de l’EXE. Les chemins sont transmis aux processus enfants. Le cache conserve les archives vérifiées pour permettre les réparations hors ligne. Un dossier de destination court avec plusieurs Gio libres réduit les problèmes de chemin des outils Android.

## HD Standard 2.0

Placez le fichier séparé `NitroKart3D-HD-Standard-2.0.zip` à côté de l’EXE. Choisissez une destination puis **Exporter HD Standard 2.0**. L’export copie le ZIP de 4 020 588 octets dont le SHA-256 est `d97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6`. Le launcher Android compatible importe le ZIP directement par **Pack HD** → **Importer le ZIP**. L’export Standard fonctionne hors ligne.

## Entrées et profils

| Profil | Entrées locales | Outils préparés à la demande |
| --- | --- | --- |
| Java/JNI `arm64-v8a`, API 28 minimum | `AndroidManifest.xml`, `native.c`, sources dans `java/`, ressources facultatives dans `res/`. Le code JNI se lie en `libportable.so`. Voir `fixture/` pour le format. | JDK Temurin 25.0.5.1+2 x64, Build-Tools 36.0.0, plateforme 36.1, NDK r29 `29.0.14206865` ciblé ARM64. |
| Projet CMake, CLI | Plan JSON `version: 1` avec `inputs` associant chemins relatifs et SHA-256, `target` partagé, `cmake` (dossier de `CMakeLists.txt`) et `launcher` (plan Android). `api` est facultatif. Le profil `guest` facultatif donne `image`, `ranges`, `profile` et éventuellement `frontend`, pour un binaire local accessible et autorisé. | Chaîne Android, Python 3.13.15 x64, CMake 3.22.1/Ninja, Ghidra 12.2 si `guest` est présent. |
| Recompilation 1.7.7 | IPA locale de SHA-256 `1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1`, `native-kit/recipe.json`, sources `native-kit/inputs/`, et plan du launcher `native-kit/launcher/sources.tsv`. Le profil épingle les empreintes du Mach-O, les 2 192 plages P-code, les résultats AOT et les outils. Le contrôle natif refuse les exécutables chiffrés. | Chaîne Android, Ghidra 12.2, Python 3.13.15, touchHLE 0.3.0 et, pour le launcher fourni, Pillow 12.3.0 et Real-ESRGAN NCNN Vulkan 0.2.5.0. |

Le launcher 1.7.7 génère ses ressources depuis votre IPA locale. Il utilise douze PNG, dix pour les icônes classiques et rondes aux cinq densités Android et deux pour les couches adaptatives et monochromes. La recette Real-ESRGAN existante reste prioritaire si Vulkan fonctionne. Si l’inférence Vulkan est indisponible ou échoue, le Builder redimensionne l’icône locale sur CPU avec Lanczos et conserve les mêmes marges, densités et variantes adaptatives. La netteté du rendu CPU diffère de la référence Real-ESRGAN. Le reçu identifie la méthode. Pour un essai reproductible, lancez le Builder avec la variable de processus NITRO_BUILDER_ICON_CPU à 1. Les XML adaptatifs et la couleur de fond sont vérifiés par le plan. Le résultat communautaire utilise `nc.overclock.nitro.recomp.community` et s’écrit sous `NitroKart3D-Builder-3.1` avec son reçu et ses empreintes. Sur Android, importez la même IPA dans le launcher.

Le plan Android TSV commence par `nitro-launcher<TAB>1` et `dex-sha256<TAB>empreinte` (ou le plan `nitro-launcher<TAB>2` avec `dex-sha256<TAB>auto` pour un projet générique). Chaque ligne suivante contient `java` ou `android`, le chemin relatif du fichier et son SHA-256, séparés par des tabulations. Les ressources Android se placent sous `android/`. Pour une configuration de mainteneur, `NITRO_BUILDER_AUTHORIZED_RECIPE`, `NITRO_BUILDER_SOURCE_ROOT` et `NITRO_BUILDER_LAUNCHER_PLAN` acceptent des chemins absolus. Un plan de launcher fourni pour la 1.7.7 reste soumis au DEX épinglé.

## Installer l’APK sur Android

1. Copiez l’APK généré sur un appareil **ARM64 sous Android 9 ou ultérieur**. Ouvrez le fichier sur l’appareil et confirmez l’installation dans Android. Selon le téléphone et l’application qui ouvre le fichier, Android peut demander d’autoriser cette source.
2. Démarrez le launcher et importez la même IPA compatible. Le ZIP HD Standard reste facultatif.
3. Pour une mise à jour, installez le nouvel APK par-dessus l’application existante. Android vérifie l’identifiant, le certificat et le numéro de version. Réutilisez le dossier de signature du Builder qui a produit l’APK installé. Conservez l’installation existante si Android signale un conflit de certificat et retrouvez sa clé d’origine. [Conditions de mise à jour Android](https://developer.android.com/google/play/app-updates)

Le dispositif, le pilote graphique et la température influencent les performances. Le réglage 120 FPS demande une cadence élevée et l’appareil décide du mode d’affichage réellement disponible.

## Ligne de commande

Le troisième argument est le journal. Attendez que le processus Windows se termine avant de lire le code retour. Ajoutez `--isolated` à la fin des commandes de préparation ou de build pour utiliser uniquement le cache des outils gérés.

```powershell
.\NitroKart3D-Recomp-Builder.exe --cli prepare-android C:\build\prepare.log
.\NitroKart3D-Recomp-Builder.exe --cli prepare-game C:\build\prepare-game.log
.\NitroKart3D-Recomp-Builder.exe --cli fixture C:\build\fixture.log C:\build\fixture
.\NitroKart3D-Recomp-Builder.exe --cli android-project C:\build\projet.log C:\sources\projet C:\build\projet
.\NitroKart3D-Recomp-Builder.exe --cli cmake-project C:\build\cmake.log C:\sources\plan.json C:\build\cmake
.\NitroKart3D-Recomp-Builder.exe --cli restore-icon C:\build\icone.log C:\local\jeu.ipa C:\build\icones
.\NitroKart3D-Recomp-Builder.exe --cli apk C:\build\apk.log C:\local\jeu.ipa C:\build\apk
.\NitroKart3D-Recomp-Builder.exe --cli standard C:\build\standard.log C:\build\hd
```

Les journaux de préparation `TOOL_PATH`, `LOCAL` et `CACHE` identifient les chemins retenus. `NETWORK_BYTES` mesure les octets reçus pendant l’opération et `PORTABLE_CACHE_BYTES` les tailles logiques des fichiers du cache à la fin. Les profils gérés acceptent aussi les outils locaux configurés via `JAVA_HOME`, `ANDROID_SDK_ROOT`, `NITRO_BUILDER_NDK`, `NITRO_BUILDER_BUILD_TOOLS`, `NITRO_BUILDER_ANDROID_JAR`, `NITRO_BUILDER_PYTHON`, `NITRO_BUILDER_GHIDRA`, `NITRO_BUILDER_CMAKE_BIN`, `NITRO_BUILDER_REALESRGAN` et `NITRO_BUILDER_TOUCHHLE_ZIP` si les contrôles de compatibilité réussissent. Les sous-commandes techniques 3.0 `export-ranges`, `native-host` et `runtime-android` restent utilisables avec leurs chemins explicites.

## Recompiler la distribution Windows

Depuis l’archive des sources extraite, exécutez `.\Build.ps1 -OutputDirectory C:\build\Builder-3.1`. Le compilateur .NET Framework x64 de Windows compile l’EXE. `-StandardZip` accepte facultativement une copie du Standard portant l’empreinte ci-dessus.
