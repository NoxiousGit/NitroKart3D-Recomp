# Nitro Kart 3D Recomp 2.2.1 · Builder 1.1.8

## 2.2.1 — Tutorial fixes

This update improves the tutorial experience on widescreen displays and fixes several interface positioning issues.

- Fixed the tutorial confirmation button position on widescreen displays.
- Corrected the associated touch area to match the button's visual position.
- Recentered tutorial dialogue boxes and character presentation.
- Fixed the animated pointing hand so that it correctly targets the item button across supported aspect ratios.
- Fixed HD model selection during tutorial dialogues when a compatible pack supplies the replacement model.
- Preserved the original 3:2 presentation and existing Story Mode dialogue layout.

Existing compatible HD packs remain supported. No HD pack update is required. Neither the Builder nor HD Standard 2.0 supplies the private character models.

# Nitro Kart 3D Recomp 2.2 · Builder 1.1.7

## What's new in 2.2

### Game and Android

- In widescreen mode, clouds and mountains now move with turns again. Panoramas retain their proportions and the original lighting effects.
- The immersive LL06 launcher fills the display and keeps the track visible during screenshots and temporary focus changes. Adaptive refresh rates are unchanged.
- Music and sound effects resume after backgrounding, preserving playback position when the stream allows. Notifications that allow temporary volume reduction no longer trigger a full pause. Exclusive interruptions still take priority.

### HD mode

- With a 24-bit depth buffer, Fairy 1 now uses an HD draw distance of 1,050 instead of 700. The pink castle becomes visible sooner after the first turn. Other tracks retain their previous settings.
- With compatible replacement models supplied separately, visible opponents keep their detailed models in Story and Cup races. Improved material color handling prevents dark stripes during boosts.
- The public Standard 2.0 pack remains compatible. Neither Standard nor the Builder includes the private driver, kart or scenery models.

### Installation and updates

Use Windows x64 Builder 1.1.7 with your compatible 1.7.7 IPA. Keep the cache, signing folder and password. To retain your data, install the APK over the existing app using the same application ID and signing key. Static ARM64 recompilation, race rules and physics remain unchanged.

# Nitro Kart 3D Recomp 2.1 · Builder 1.1.6

## What's new in 2.1

### Story Mode HUD

- On widescreen displays, driver portraits, their frames and Wumpa Fruit counters now line up with the sides of the screen. Lap numbers and the checkered flag move together.
- The item slot and its quantity now sit to the left of the lap counter in widescreen Story races. Tap the slot in its new position to use an item. Cup races and the original 3:2 layout keep their previous positions.
- The mission dialogue confirmation button and its touch area now follow the right edge.
- Fixed clipping of the minimap in the original 3:2 view.

### HD graphics

- The renderer now checks that a replacement driver model has its matching texture before drawing it. This prevents incorrect colors when the texture is missing.
- Improved how the game selects matching textures for mission interfaces and materials. The available replacements depend on the installed pack.

### Widescreen and rendering

- Fixed stretched clouds and panoramic backgrounds. Widescreen now reveals more scenery at the sides while keeping the original proportions.
- Preserved the original sunbeams, lens flares and camera-dependent lighting.

### Race starts

- Fixed a brief camera jump during the starting countdown. Race timing and physics are unchanged.

# Builder 1.1.1

Added an interactive launcher.
