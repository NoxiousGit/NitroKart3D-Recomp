# NitroKart3D-Recomp

NitroKart3D-Recomp is an experimental Android ARM64 port based on static translation of an ARMv6/Thumb iOS executable. Version 1.0 was approved and archived privately by the project owner. This repository currently documents the project; it does not contain a buildable game, a game APK, original assets, or a ready-to-run launcher.

## Observed features

The archived standard build reached the original menu on a Galaxy S23+. Documented tests include local selection of an original archive, touch input, Android sensor input, audio, pause/resume and graphics options. A bounded release test measured 59.93 and 118.22 system presentations per second in a course at the corresponding display settings. These are observations from the particular tested builds and device, not guarantees for every course, feature or device. The owner also reported exercising the controls, a collision, a pickup, music and effects. The release was approved within the documented test limits.

## Technology

The prototype reads an authorized, accessible ARMv6 Mach-O image and uses Ghidra SLEIGH raw P-code to generate LLVM IR. LLVM compiles the result ahead of time to AArch64; the translated code works with an explicit 32-bit guest state and dispatches supported indirect targets. Android compatibility services bridge platform calls. The standalone synthetic recompiler prototype and its tests are maintained separately as `static-recompiler-public` in this local review; no public URL has been assigned yet.

The synthetic pipeline was validated on bounded ARMv6/Thumb fixtures against an independent Unicorn ARM1176 reference. These tests do not establish general compatibility or authorize redistribution of game code. The full runtime, game-specific integration and original launcher remain private pending a clean separation and license review.

## Distribution and status

No proprietary executable, translated game code, game resources, save files, signing keys or game APK is included. This repository does not provide instructions to bypass protections. No build of the game can be reproduced from these materials alone. The game-specific runtime includes adaptations of touchHLE; any future distribution must preserve the applicable MPL 2.0 obligations and review all other dependencies. Project documentation is provided under MIT; third-party names and marks remain with their owners. This independent project is not affiliated with or endorsed by the original rights holders.

The source repository and this README are local review drafts; publication requires the owner's approval. Game APK distribution requires separate authorization from the relevant rights holders.
