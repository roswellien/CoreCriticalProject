# MechWarrior 3 Rebuild 1.10.1 (2026-12-04)

Joystick buttons up to 128 bind.

## Fixed

- **Joystick buttons up to 128 bind.** 1.10.0 raised the limit to 63, and a
  stick with add-on modules has more. Now every button up to 128, the most
  Windows gives one device, binds in the controls screen, and the controls
  file keeps it. A stick or HOTAS your computer sees as a gamepad has its
  buttons up to 128 too. 1.10.0 reads a button past 63 in that file as a
  different button or none.

## For modders

- **The weapon checker names the DAMAGE_ANIMATION the game uses.** A
  weapon's IMPACT takes its DAMAGE_ANIMATION from the first place it appears
  in IMPACT, a ground type's block included, and plays it on every hit, on
  anything. The checker in `tools/weapon-patch` used to call a later copy in
  another ground type's block a field the game never reads. It now names the
  copy the game uses, its line and block, both animations when they differ,
  and how to get the one you meant. The modding reference says the same.

## Versions

- MechWarrior 3: 1.10.1. Your pilots, saves, settings, mods and game files
  are kept.
