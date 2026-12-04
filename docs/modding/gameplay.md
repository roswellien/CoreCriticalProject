# Define gameplay

The gameplay payload is an ordinary MW3-RE mod folder. `pack.json` points to it;
`mod.txt` adds the roster row; the mech definition supplies its playable data.
Writing `provides.mechs` in a manifest alone does not create a mech.

## The mech row

The verified example uses:

```text
mech=community_thor_b tech=clan mass=70 class=heavy model=thor title=Community Thor B
```

| Field | Meaning and constraints |
| --- | --- |
| `community_thor_b` | Permanent mech name; letters, digits, `_` and `-`, up to 40 characters. Must not collide with stock or earlier mounted rows. |
| `tech=clan` | Lab technology base: `clan`, `sphere` or `any`. |
| `mass=70` | Maximum tonnage: 10–100 in steps of 5. |
| `class=heavy` | Roster class: `light`, `medium`, `heavy` or `assault`. Keep it consistent with your intended mech. |
| `model=thor` | Base model and associated motion/sound identity. If omitted, defaults to the mech name, which then needs its own resources. |
| `title=Community Thor B` | Player-visible name; consumes the rest of the line, so keep it last. |

The runtime assigns mod mechs after the stock roster, starting at 20. Index 19
is reserved for “no mech”. Never assign a numeric ID or save one as your pack's
durable identity. Multiple enabled packs can add different rows; order affects
session indices, and a duplicate name loses to the earlier row.

## The definition file

The example's file is `mod/zbd/dfn_community_thor_b.zrd`. It is text in the game's
parenthesized reader syntax, generated from your installation. A loose `.zrd`
here must be text; copying a binary archive entry to that path is not sufficient.
The runtime also reads supported reader JSON/archive forms, but you do not need
those forms to build this example.

Edit a copy and change one thing at a time. Keep `version` at 2. Use the Lab's
normal configuration checks rather than expecting manifest tonnage to repair an
invalid loadout. Some familiar-looking original keys are not used: for example,
the reader's top-level `parts` block is looked up but ignored. Do not infer new
gameplay behavior from a field that merely parses.

| Area | Relevant data and practical rule |
| --- | --- |
| Movement | `max_turn_rate`, `accel_rate`, `decel_rate`, torso/aim limits and motion records. Top-level turn rate is in radians/second and the game uses half its value. |
| Engine and speed | Loadout `engine` uses `rating`, `xl` and optional `max_turn_rate`; engine rating, mass and the game's rules determine speed. The donor text contains `max_speed`, but the current engine reader does not use it as an arbitrary speed override. |
| Structure | Loadout `internal` selects standard or `endosteel`; tonnage affects the game's structure tables. Changing a model's size does not change this. |
| Armour | Each configuration's `armor` holds `mass`, `ferro-fibrous`, `head`, `torso` front/rear, `torsolr` front/rear, `arms` and `legs`. Values for limbs and side torsos apply to each corresponding part. Points must agree with armour mass and fit the mech. |
| Weapons | Configuration `weapons` entries name an existing weapon, a firepoint, group 1–5 and any ammunition bins. At most 16 weapons are retained; do not rely on truncation. |
| Equipment | Configuration `equipment` uses existing game equipment names and locations. Packs do not define new equipment behavior with arbitrary names. |
| Presentation | `hud`, `camera`, `animations` and `skins` must reference resources the mounted game actually has. |

The starter keeps the Thor's primary engine rating 350, XL engine, 9.5 tons of
ferro-fibrous armour, and primary weapons `LB10XAC`, `LRM15` and `ERPPC` with their
existing firepoints. These values came from the verified local starter; they
are not a new balanced loadout supplied by this guide.

## Hardpoints and muzzles

The definition's `firepoints` records name nodes in the base model. Each describes
its `part`, `radius` and `share`; a weapon entry then selects one of those named
points. In the example, `firepoint01` belongs to `rarm`, and the primary ERPPC
uses it. Armour locations, ammunition parts and visual bone names are related
but are not interchangeable fields.

Keep the starter's known-good points until you have a compatible base model.
Adding an HD barrel does not create a new firepoint, and `pack.json` has no general
hardpoint editor. Validate origin, direction, spread, limb loss and recoil by
firing the weapon in game.

## Roster, Lab and multiplayer

A valid mounted mech row is available to the Instant Action and Mech Lab lists.
Mech Lab inventory still depends on mode and pilot; adding a pack does not grant
campaign salvage. Test in an Instant Action setup with an unrestricted stockpile
before diagnosing absence in a restricted campaign as a pack defect.

Keep the primary configuration key `MSG_CONFIG_PRIMARY`. Preserve loadout names
and the mech ID when updating a pack, and test saved pilots before distributing
an update or removing content they need.

Multiplayer compares mounted gameplay data, including mech rows and changed
gameplay files. Players need matching gameplay, not merely the same display
name or HD settings. A mismatch prevents joining/locking and reports the
differing mods. Packs are not sent automatically to other players. Cosmetic
choices may differ locally; every player still needs the original-format base
and compatible gameplay data. Stock campaigns remain stock through launcher
PLAY; test an explicitly modded campaign separately if you offer one.
