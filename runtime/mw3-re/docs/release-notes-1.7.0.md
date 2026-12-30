# MechWarrior 3 Rebuild 1.7.0 (2026-11-27)

A MechWarrior 3 disc in a drive is found, and a crash at quit is fixed.
Nothing in play changes.

## New

- **A MechWarrior 3 disc in a drive is found.** When no installed copy is
  found, the game's search offers the disc in your CD or DVD drive, and so
  does the launcher. A Pirate's Moon disc is not offered for MechWarrior 3.

## Fixed

- **A dropped download picks up where it stopped** instead of starting over:
  it is tried again 5 seconds later, up to five times while each try gets
  further.
- **A crash at quit after the sound output changed.** The game now uses SDL
  3.4.20, which fixes a crash on quitting after the computer's default sound
  output changed while it ran (headphones or a headset plugged in or out).
  The launcher 1.8.0 crashed this way; the games get the same fix.

## Versions

- MechWarrior 3: 1.7.0. Your pilots, saves, settings, mods and game files are
  kept.
- After updating the launcher, press UPDATE ALL.
