# NitroKart3D Recomp Builder 1.0

[English](README.md) · [Licences et crédits](CREDITS.md)

Le ZIP Windows portable pèse environ **563 Ko**. Avec un cache vierge, le profil IPA 1.7.7 télécharge environ **1,75 Go** et conserve environ **3,68 Go** dans le cache. La chaîne Java/JNI seule utilise environ 1,10 Go de téléchargement et 2,04 Go de cache.


Téléchargez le [Builder Windows 1.0, ses sources et HD Standard facultatif](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/2.0). Le Builder traduit à l’avance l’exécutable ARMv6/Thumb pris en charge en ARM64 natif. Le jeu utilise ce code traduit et des services de compatibilité Android. Sur Galaxy S23+, un segment de course a atteint environ 120 images par seconde. Le launcher propose le plein écran élargi, l’icône restaurée localement et le Standard facultatif.

## Démarrage sur Windows x64

1. Extrayez le ZIP Windows dans un dossier où vous pouvez écrire. Lancez `NitroKart3D-Recomp-Builder.exe` depuis ce dossier. Le programme utilise .NET Framework 4.8, fourni sur Windows 11 et présent sur les versions prises en charge de Windows 10.
2. Sélectionnez votre IPA locale 1.7.7 autorisée et cliquez sur **Générer l’APK Android 2.0**.
3. Le Builder détecte, télécharge et prépare automatiquement les dépendances manquantes pendant la génération. Il réutilise les outils compatibles et les téléchargements vérifiés déjà présents. La barre indique l’étape et la progression du téléchargement ou de l’extraction ; une reprise est possible si le serveur la prend en charge. Après un échec, les exports Ghidra et objets AOT déjà validés sont réutilisés après vérification de leur empreinte.
4. Conservez une copie privée du dossier de signature indiqué dans le journal. Pour une installation courte, il se trouve dans `portable-cache/signing` ; sinon, dans le cache court par installation sous `%LOCALAPPDATA%\NK3`. Le fichier PKCS#12 et son mot de passe permettent de signer les mises à jour Android avec le même certificat. Utilisez ce dossier dans le cache de la nouvelle distribution si vous déplacez ou mettez à jour le Builder.

Le Builder utilise `portable-cache` à côté de l’EXE lorsque le chemin est court, sinon un cache court par installation sous `%LOCALAPPDATA%\NK3`. Les téléchargements et clés existants sont copiés et vérifiés ; les originaux sont conservés. Les chemins sont transmis aux processus enfants. Le cache conserve les archives vérifiées pour permettre les réparations hors ligne. Un dossier de destination court avec plusieurs Gio libres réduit les problèmes de chemin des outils Android.

Pour mettre à jour sans retélécharger les dépendances, extrayez la nouvelle archive dans le même dossier d’installation et conservez le cache et la clé de signature.

Le candidat de développement 3.1.1 corrigé a généré un APK fonctionnel et le jeu a été testé sur un PC extérieur au développement, avant la finition visuelle et la numérotation publique 1.0.

## HD Standard 2.0

Téléchargez séparément `NitroKart3D-HD-Standard-2.0.zip` depuis la [release 2.0](https://github.com/NoxiousGit/NitroKart3D-Recomp/releases/tag/2.0). Importez-le directement dans le launcher Android via **Pack HD** → **Importer le ZIP**. Son SHA-256 est `d97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6`.

## Entrées et profils

| Profil | Entrées locales | Outils préparés à la demande |
| --- | --- | --- |
| Java/JNI `arm64-v8a`, API 28 minimum | `AndroidManifest.xml`, `native.c`, sources dans `java/`, ressources facultatives dans `res/`. Le code JNI se lie en `libportable.so`. Voir `fixture/` pour le format. | JDK Temurin 25.0.5.1+2 x64, Build-Tools 36.0.0, plateforme 36.1, NDK r29 `29.0.14206865` ciblé ARM64. |
| Projet CMake, CLI | Plan JSON `version: 1` avec `inputs` associant chemins relatifs et SHA-256, `target` partagé, `cmake` (dossier de `CMakeLists.txt`) et `launcher` (plan Android). `api` est facultatif. Le profil `guest` facultatif donne `image`, `ranges`, `profile` et éventuellement `frontend`, pour un binaire local accessible et autorisé. | Chaîne Android, Python 3.13.15 x64, CMake 3.22.1/Ninja, Ghidra 12.2 si `guest` est présent. |
| Recompilation de l’IPA 1.7.7 | IPA locale de SHA-256 `1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1`, `native-kit/recipe.json`, sources `native-kit/inputs/`, et plan du launcher `native-kit/launcher/sources.tsv`. Le profil épingle les empreintes du Mach-O, les 2 192 plages P-code, les résultats AOT et les outils. Le contrôle natif refuse les exécutables chiffrés. | Chaîne Android, Ghidra 12.2, Python 3.13.15, touchHLE 0.3.0 et, pour le launcher fourni, Pillow 12.3.0 et Real-ESRGAN NCNN Vulkan 0.2.5.0. |

Le launcher Android 2.0 génère ses ressources depuis votre IPA locale. Il utilise douze PNG, dix pour les icônes classiques et rondes aux cinq densités Android et deux pour les couches adaptatives et monochromes. La recette Real-ESRGAN existante reste prioritaire si Vulkan fonctionne. Si l’inférence Vulkan est indisponible ou échoue, le Builder redimensionne l’icône locale sur CPU avec Lanczos et conserve les mêmes marges, densités et variantes adaptatives. La netteté du rendu CPU diffère de la référence Real-ESRGAN. Le reçu identifie la méthode. Pour un essai reproductible, lancez le Builder avec la variable de processus NITRO_BUILDER_ICON_CPU à 1. Les XML adaptatifs et la couleur de fond sont vérifiés par le plan. Le résultat communautaire utilise `org.nitrokart3d.recomp` et est enregistré dans le dossier choisi avec son reçu et ses empreintes. Sur Android, importez la même IPA dans le launcher.

Le plan Android TSV commence par `nitro-launcher<TAB>1` et `dex-sha256<TAB>empreinte` (ou le plan `nitro-launcher<TAB>2` avec `dex-sha256<TAB>auto` pour un projet générique). Chaque ligne suivante contient `java` ou `android`, le chemin relatif du fichier et son SHA-256, séparés par des tabulations. Les ressources Android se placent sous `android/`. Pour une configuration de mainteneur, `NITRO_BUILDER_AUTHORIZED_RECIPE`, `NITRO_BUILDER_SOURCE_ROOT` et `NITRO_BUILDER_LAUNCHER_PLAN` acceptent des chemins absolus. Un plan de launcher fourni pour la 1.7.7 reste soumis au DEX épinglé.

## Installer l’APK sur Android

1. Copiez l’APK généré sur un appareil **ARM64 sous Android 9 ou ultérieur**. Ouvrez le fichier sur l’appareil et confirmez l’installation dans Android. Selon le téléphone et l’application qui ouvre le fichier, Android peut demander d’autoriser cette source.
2. Démarrez le launcher et importez la même IPA compatible. Le ZIP HD Standard reste facultatif.
3. Pour une mise à jour, installez le nouvel APK par-dessus l’application existante. Android vérifie l’identifiant, le certificat et le numéro de version. Réutilisez le dossier de signature du Builder qui a produit l’APK installé. Conservez l’installation existante si Android signale un conflit de certificat et retrouvez sa clé d’origine. [Conditions de mise à jour Android](https://developer.android.com/google/play/app-updates)

Profitez d’une expérience de jeu fluide jusqu’à 120 FPS, avec un mode plein écran élargi optionnel sur les appareils Android compatibles.

## Ligne de commande

Le troisième argument est le journal. Attendez que le processus Windows se termine avant de lire le code retour. Ajoutez `--isolated` à la fin des commandes de préparation ou de build pour utiliser uniquement le cache des outils gérés.

```powershell
.\NitroKart3D-Recomp-Builder.exe --cli fixture C:\build\fixture.log C:\build\fixture
.\NitroKart3D-Recomp-Builder.exe --cli android-project C:\build\projet.log C:\sources\projet C:\build\projet
.\NitroKart3D-Recomp-Builder.exe --cli cmake-project C:\build\cmake.log C:\sources\plan.json C:\build\cmake
.\NitroKart3D-Recomp-Builder.exe --cli restore-icon C:\build\icone.log C:\local\jeu.ipa C:\build\icones
.\NitroKart3D-Recomp-Builder.exe --cli apk C:\build\apk.log C:\local\jeu.ipa C:\build\apk
```

Les journaux de préparation `TOOL_PATH`, `LOCAL` et `CACHE` identifient les chemins retenus. `NETWORK_BYTES` mesure les octets reçus pendant l’opération et `PORTABLE_CACHE_BYTES` les tailles logiques des fichiers du cache à la fin. Les profils gérés acceptent aussi les outils locaux configurés via `JAVA_HOME`, `ANDROID_SDK_ROOT`, `NITRO_BUILDER_NDK`, `NITRO_BUILDER_BUILD_TOOLS`, `NITRO_BUILDER_ANDROID_JAR`, `NITRO_BUILDER_PYTHON`, `NITRO_BUILDER_GHIDRA`, `NITRO_BUILDER_CMAKE_BIN`, `NITRO_BUILDER_REALESRGAN` et `NITRO_BUILDER_TOUCHHLE_ZIP` si les contrôles de compatibilité réussissent. Les sous-commandes techniques 3.0 `export-ranges`, `native-host` et `runtime-android` restent utilisables avec leurs chemins explicites.

## Recompiler la distribution Windows

Depuis l’archive des sources extraite, exécutez `.\Build.ps1 -OutputDirectory C:\build\Builder-1.0`. Le compilateur .NET Framework x64 de Windows compile l’EXE. `-StandardZip` accepte facultativement une copie du Standard portant l’empreinte ci-dessus.

## Soutenir le projet

Si ce projet vous est utile, vous pouvez soutenir bénévolement son développement et sa maintenance sur [Ko-fi](https://ko-fi.com/noxiousdev). Les contributions soutiennent uniquement le travail de développement ; elles ne donnent accès à aucun jeu, fichier IPA ou contenu propriétaire.
