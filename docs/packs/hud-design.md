# Modular in-mission HUD

Design for issue 686, 2026-11-28. This is a proposal for the owner to agree before a
contract PR. It changes no contract, schema or runtime behavior. The ten decisions in
[the pack README](README.md#decisions) stand. The owner's answers so far are in
[Owner direction](#owner-direction-2026-11-28) and
[Owner direction, 2026-12-13](#owner-direction-2026-12-13).

Recommend named artwork first, then visual layout, then a small set of data-only
elements. Keep `ui` and `game:mw3`. Give `ui` a typed HUD profile. Keep old hash-named
packs working. A visual pack may rearrange information the original HUD already shows.
It may not reveal hidden information, add precision or change aiming and sensing.

All statements about today's implementation are **from reading, not run**, at commit
`696272bd63c8a6629d245433ff4619776ec0f348`. No game installation was opened. Tests below
are existing source evidence or proposed acceptance checks, not results of this task.
This note advances the design boundary only. It establishes no new live behavior or
whole-game fidelity result.

Terms used below:

- Native means the ported game running here, rather than the original executable.
- A schema is the machine-checked set of allowed fields and types for a data file.
- A renderer turns drawing commands into pixels. A primitive is a line, box or polygon.
- A draw group tags commands belonging to one piece. A scope marks its start and end.
- The CPU shadow is the native pixel canvas retained for game reads and screen effects.
- RGB565 is 16-bit color with 5 red, 6 green and 5 blue bits. RGBA adds an opacity channel.
- Premultiplied alpha means RGB color has already been multiplied by that opacity.
- An enum is a fixed set of named states. RNG state controls the sequence of random numbers.
- FP state is the processor's floating-point rounding and exception state.

## Owner direction, 2026-11-28

The owner read this note and answered on 2026-11-28. Where this section and a later
section disagree, this section wins.

**Agreed.** Decisions 1, 2, 9 and 10 in [section 10](#10-decisions-for-the-owner):
named artwork is the first slice, `ui` gains a typed HUD profile, the launcher shows
the resolved per-piece list, and C and E take the narrow folder extensions.

**Contract in three steps, not one.** The first contract PR covers named artwork only.
The layout contract is written once named artwork works in a live native run. The
element contract follows the layout contract. Sections 3 to 5 stay a proposal until
then, and decisions 3 to 8 stay open, except as the loadout policy below narrows
decision 4.

**What the owner wants modders to be able to make.** All three stages are wanted:
reskins, new layouts and new readouts. The owner named weapon ranges, weapon groups
and new reticles as examples of readouts. This note, as first written, does not
deliver all three:

| Wanted | What this note gives | Gap for the later contracts to settle |
| --- | --- | --- |
| New reticles | Replacement artwork per `aim.state`, tint, size and hide. The aim point cannot move. `aim.state` already tells a pack whether the aim point is in range. | No value says whether the selected target is in range while the crosshair is off it, and none says it per weapon. Packs cannot compare two numbers, so the runtime must supply these. |
| Weapon groups | `weapons[]` rows in native group order with a `mark` field. | No field says which group a weapon is in. In single fire, only the current weapon is marked, so the rest of the bracketed group cannot be told apart. |
| Weapon ranges | Nothing. `weapons[]` has no range field. | A per-weapon range field. |

What the source shows (from reading, not run):

- `weapon_group` gives a weapon's group ([hud.h][hud-h], [app_hud.cpp][app-hud]).
- `group_range` calls `group_max_range` in `weapon_planner.cpp`. It gives the current
  group's longest range in group fire only. In chain and single fire it gives the
  current weapon's range.
- `HudReticle::aim_state` already compares the aim distance with that range. It
  shows the "cannot" image when the aim point is out of range and the "over" image
  only when it is in range. So an in-range reticle at the aim point needs no new
  value. `aim_state` also compares the selected contact's distance with the range,
  but uses that only to decide lock, never as a state it draws.
- The in-mission weapons panel never prints a weapon's range.

So the note's rule in sections 4 and 5, read strictly, blocks per-weapon range, a
group number for weapons outside the current group, and a selected-target-in-range
value. The owner settled the policy on 2026-11-28; two points remain for the
element contract:

- **Policy (agreed).** A visual-only pack may show fixed facts about the player's
  own loadout: each weapon's range and which group it is in. Hidden live state
  (enemy data, lock countdown, anything in section 4's rejected list) stays out.
  This widens the rule in sections 4 and 5 and answers decision 4 for these facts
  only. Such a pack still does not count toward the multiplayer match.
- **Evidence.** Whether the Mech Lab already shows the player each weapon's range
  and group before launch. That code was not read for this note.
- **Details.** Whether range means the fixed figure or the live one (beams halve
  their range underwater, `WeaponType::half_range`), and whether in-range compares
  against the displayed rounded target range or the exact distance.

**Order.** Adding elements is wanted as much as rearranging, so the element work
(tasks 15 and 16) moves ahead of the complex pieces (tasks 11 to 14). The task
numbers in section 9 are kept as written; the order is 1 to 10, then the static
work below, then 15 and 16, then 11 to 14, then 17 and 18.

One piece of the complex work must come first. The two reviewers disagreed on
whether elements can precede tasks 11 to 14; the source supports the stricter
reading. `GpuHud::finish` drops every recorded drawing command for a frame once
anything has written to the CPU canvas, and falls back to uploading that canvas.
Section 3 records that damage static writes to the CPU canvas. If so, added elements
(and the piece transforms of task 10) would vanish whenever static plays. Whether
static reaches that path was read, not run; the first task of this step is to
confirm it in a native run. If confirmed, static must stop forcing the whole-frame
fallback before task 10 or task 16 can be accepted.

Two more limits of the earlier element work, both to be written into the element
contract:

- `under-hud` cannot mean "before the first native HUD pass" as section 4 says.
  `Hud::draw3d` draws the transparent panels and the MFD and target views before the
  2D pass, and anything in the GPU HUD draws over them.
- Until tasks 11 to 14 land, the radar, target panel, MFD, objectives and messages
  cannot be hidden. A pack can add a readout beside them but not replace them.

**Corrections from review, 2026-11-28.** These apply to later sections, which are
otherwise left as first written:

- **Contract split and section 8.** Section 8 proposes one `modular-hud-v1` registry
  holding artwork, pieces and elements, and rejects unknown fields. The first
  contract must not adopt that text whole. It must say how the registry grows: a
  reader of the artwork-only version meets `pieces` and `elements` later, so either
  the registry's `schema_version` rises with each step or the profile name does.
  Task 1 decides which. Task 4's "whole records" means artwork records only.
- **`ui` bindings per pack.** Neither the pack check nor the runtime limits how many
  `ui` bindings one pack holds, and the content report names every one
  `game:mw3/ui`. Task 1 must say whether one pack may carry a menu registry and a
  HUD registry together, and how the report tells them apart.
- **First usable result.** Task 6 gives a result a developer can show with runtime
  arguments. A modder needs task 8 as well, to make the image files without the
  private component list today's tool reads. A launcher user needs task 7: the
  launcher passes `--pack-library` only when a gameplay pack is installed, so a
  HUD-only pack is not reached from the launcher before then.
- **Ownership.** Tasks 4 and 6 change `runtime/mw3-re/src/upgrades/mods/`, which
  `workstreams.md` gives to stream B. Decision 10 extended C to the HUD adapter and
  renderer seams only. Task 2 must either give those two tasks to B or record B's
  agreement to C's edits there.
- **`aim.state` snapshot.** Section 4 takes the value snapshot after
  `program_hud_update`. `Hud::update` resets `reticle.state` to 5 (unset) before it
  returns, so a snapshot taken then never sees the state. Calling
  `HudReticle::aim_state` again to recover it would change lock state and play
  sounds. The state must be copied inside `Hud::update`, before the reset.
- **Report names.** `hud/element/<pack-id>/<local-id>` can reach 85 characters. The
  content report caps a name at 80. The element contract must shorten the form or
  raise the cap.
- **Texture lifetime.** Section 2's list of places that forget a name must include
  `texture_free`, as section 8 already says. `HudPanel::set_size` allocates textures
  without going through `made`.
- **State lights.** Replacement artwork for the shared status lights must keep the
  state bands distinguishable. The recolor rule in section 3 covers palettes but
  not replaced pixels.

## Owner direction, 2026-12-13

The owner said the HUD must be modular and must have hooks that show more information,
naming weapon ranges and enemy mech loadouts, "etc.". Where this section and an earlier
section disagree, this section wins.

**Modular means all of the HUD.** Artwork packs already work end to end (HUD packs
1.1.0 to 1.3.0). Layout, drawn shapes and text style remain the work of the layout
contract, with the drawn primitives included as the 2026-12-07 direction asked.

**Hooks are data hooks.** The runtime publishes named, read-only values; a pack places
elements and binds them to those values. Packs do not run scripts or other code. This
is section 4's value-provider model. The value list is meant to grow, so the element
contract must say how a new value is added and how a pack that names an unknown value
behaves (section 4: the element stays unused, with a problem).

**Enemy loadout: the targeted enemy, in every mode.** A pack may show the loadout of
the enemy the player has targeted, in campaign, Instant Action and multiplayer. It may
not list the loadout of other enemies. This widens the 2026-11-28 rule that kept enemy
data out, for this value only.

- **Single player.** No grant is needed, as for the player's own range and group.
- **Multiplayer.** A pack that shows enemy loadout counts as a gameplay pack. This is
  section 5's option 3: the value needs a gameplay grant that all players agree, and
  that grant contributes to the match check. A visual-only pack that names the value
  gets nothing in a match without the grant.

The owner settled the details the same day:

- **Contents.** Weapon names, and whether each weapon is destroyed. No ammunition or
  other damage state.
- **When it is published.** Only while the enemy is both targeted by the player and
  inside the player mech's sensor range. At any other time the value is absent, and an element bound to it shows
  nothing.
- **Not drawn by the shipped HUD.** Neither the original HUD nor Core Critical's own
  HUD displays enemy loadout. The runtime only publishes the value as a hook, for a
  pack to pull and show if it chooses.

"Sensor range" is the player mech's sensor range, not the radar's current range
setting. The element contract must name the source value for it.

**Layout decisions.** The owner took the recommendations for the layout contract in
[section 10](#10-decisions-for-the-owner):

- Decision 3: visual packs may move, scale, recolor and hide pieces, under section 3's
  limits, without changing the match hash. Existing `hud.zrd` mods keep their current
  classification.
- Decision 5: the first pack wins a piece's whole layout record; artwork is resolved
  separately. No field-by-field merging.
- Decision 6: shared lights and damage art have one skin per shared key in v1.
  Per-piece skins may come later as an optional extension.
- Decision 7: packs do not move the reticle or zoom window and do not change native
  piece order. They may size, tint and hide the indicators, and added elements get
  two ordered layers.

Decisions 4 and 8 are settled for enemy loadout above; the rest of the element value
list stays for the element contract.

**Order.** Unchanged from 2026-11-28. PR #959 removes the blocker that section names:
damage static no longer forces the whole-frame fallback once it merges.

## Evidence used

Paths in this note are relative to the repository root. These labels keep the tables
short. Each label names the source and the relevant functions or document sections.

- **H:** [hud.cpp][hud-cpp] and [hud.h][hud-h]. `Hud::Hud`, `setup`, `pos`,
  `data_update`, `update`, `draw3d` and the piece functions named below. These are ports
  of original functions, identified by executable addresses in their comments.
- **A:** [app_hud.cpp][app-hud]. `ProgramHudHooks`, especially `mech_f`,
  `controls_throttle`, `controls_throttle_target`, `mech_jump_fuel`, `contact_distance`,
  `part_internal`, `nav_list_*` and `weapon_*`. `program_hud_data`,
  `program_hud_update` and `program_hud_draw3d` wire them into the native program.
- **M:** [mech_hud.cpp][mech-hud]. `pilot_hud`, `viewed_hud`, `player_frame`,
  `hud_handoff`, `aim_at_point` and `mech_radar_blips_create`.
- **G:** [gpu_hud.cpp][gpu-cpp] and [gpu_hud.h][gpu-h]. `GpuHud::GpuHud`, `image`,
  `pixel`, `span`, `resolved_region`, `framebuffer_write`, `finish` and `cancel`.
- **P:** [prepared_hud.cpp][prepared-cpp] and [prepared_hud.h][prepared-h].
  `hud_identity`, `load_hud_artwork`, `HudImage` and `HudArtwork`.
- **T:** [sdl_twod_host.cpp][text-host]. `SdlTwodHost::image_get`, `image_release`,
  `made`, `DrawTextA`, `derive_text_recolour` and `hud_text_image`.
- **L:** [mw3_re_launch.py][planner], `plan_launch`'s `ui_seen` and `ui_identities`
  handling; [UiPack.cs][ui-pack], `Read` and `Apply`; [NativeGameRunner.cs][runner],
  `PlanningOptionsForSettings`; [Mw3ReLaunchRequest.cs][launch-request],
  `Mw3RePreviewOptions`.
- **R:** [pack_manifest.h][manifest-h], `PackVisual`, `PackManifestReadOptions` and
  `read_pack_manifest`; [pack_manifest.cpp][manifest-cpp], `read_visuals` and
  `read_pack_manifest`; [content_report.cpp][report-cpp], `content_report` and
  `content_report_command`. See also [modding.md, Runtime content report][modding].
- **D:** [hud.md][hud-doc], all sections, especially 3, 5, 9 and 10-27;
  [hud-plan.md][hud-plan], sections 1-6; [core-critical-hud.md][cc-hud], Resources and
  rendering, and Validation and platform boundary. These contain dated findings.
  Prefer current source when an earlier status paragraph disagrees.

## 1. What a modder can change today

### Pieces, drawings and inputs

The piece names in the second column are the proposed public names. They name drawing
groups, not new game objects. Artwork keys are listed separately below.

| Today's object | Public piece | What it draws; source of its state |
| --- | --- | --- |
| `HudRadar` | `radar` | Box, cone, range, light, map, boundary, contacts, shots, mines. |
| `HudCompass` | `compass` | Scrolling heading tape under a frame. |
| `HudReticle` | `reticle` | One of four aim images; also updates aim and lock. |
| `HudZoomWindow` | `zoom` | Zoom view, light, range/name text, box or circle. |
| `HudGauges` speed members | `speed` | Speed text, throttle bar, speed frame. |
| `HudGauges` heat members | `heat` | Cropped heat image, meter, forecast arrow, label. |
| `HudGauges` coolant members | `coolant` | Eased coolant bar, frame, label. |
| `HudGauges` fuel members | `jump-fuel` | Fuel bar and frame, only with jump jets. |
| `HudMfd` | `mfd` | Own mech view, internal damage diagram or armor bars; title. |
| `HudTarget` panel members | `target` | Target view/diagram/bars and three text lines. |
| `HudTarget` tracking members | `target-markers` | World triangle, lead circle and edge arrow. |
| `HudWeapons` | `weapons` | Up to 16 weapon rows, recycle, ammo, lights, group bracket. |
| `HudEquipment` | `equipment` | Up to 16 names, state lights and AMS ammo. |
| `HudObjectives` | `objectives` | Objective text, status column, network scores, panel. |
| `HudTimer` | `timer` | Mission time text. |
| `MessagePanel` | `messages` | Sliding mission/radio messages and their panel. |
| `Waynet` edge arrow | `waypoint-markers` | Edge direction to the selected mission/dock point. |

Sources for the table:

- Radar: H `HudRadar::attach`, `update`, `update_contacts`, `reset_boundary`;
  A `mech_sensor_range`, `mech_contact`, `contact_on_radar`, `radar_shot`, `mine`,
  `radar_boundary`, `network_marker`. Contacts use the player's contact list and team
  masks, not an unconditional list of enemies. Map images come from
  [mission_map.cpp][map-cpp], `MissionMap::load_image`; `maps.zrd` supplies `bitmap`,
  `offset` and metres per pixel. A map's calibration affects contact placement.
- Compass and gauges: H `Hud::data_update`, `HudCompass::set_heading`, `update`,
  `HudGauges::read_layout`, `set_speed`, `set_throttle`, `set_heat`, `set_coolant`,
  `set_jump`. A maps the read offsets to named mech fields. In particular, `0x554` is
  **heat**, not jump fuel. Speed shown is calculated from throttle, speed factor and
  maximum speed; it is not a measurement of world velocity.
- Aim/zoom: M `player_frame`, `hud_handoff`; H `HudReticle::place`, `aim`,
  `aim_state`, `update`, `HudZoomWindow::place_camera`, `draw3d`, `update`.
  Aim ray, weapon range, selected contact and lock timer affect these drawings.
- Damage/target: H `HudDamagePart::set_level`, `HudDamageView::update_levels`,
  `HudMfd::data_update`, `update_mode`, `HudTarget::data_text`, `update_texts`,
  `track`, `shown_mode`. Diagram colors follow internal structure, not armor.
  The object called a nav list in old HUD notes is the armor display. A `nav_list_*`
  calls [armor_display.h][armor-h]'s `LanceDisplay`, implemented in
  [debriefing.cpp][debrief-cpp]. D section 9's Left records this correction.
- Weapons/equipment: H `HudWeapons::layout`, `looks`, `HudWeaponLine::refresh_line`,
  `HudEquipment::data_update`, `HudEquipLine::set_item`; A's weapon and equipment
  hooks. The current weapon manager, definitions, ammo and damage supply the rows.
- Objectives/timer: H `HudObjectives::fill`, `data_update`, `Hud::data_update`;
  A `objectives_source`, `multiplayer_scores`, `mission_time`. Today's
  `ProgramHudHooks::mission_time(bool)` ignores the argument and returns
  `mech_game_time()`. Do not promise a separate network clock from the old doc alone.
- Messages: [message_panel.cpp][messages-cpp], `MessagePanel` constructor,
  `slide`, `update`; D section 18. Waypoints: [mech_waynet.cpp][waynet-cpp],
  `waynet_icons_ref`, `Waynet::hud_arrow`; A `network_data`, `network_hud`.

Other in-mission UI exists outside `Hud`. [pocket_panel.cpp][pocket-cpp]'s
`PocketPanel::update` draws the command panel. [chat_panel.cpp][chat-cpp]'s
`ChatPanel` handles network chat input. Reserve `command-panel` and `chat` as piece
names, but leave their layout and added data out of version 1. They have input and
selection rules of their own. The developer text lines in D section 20 are not a
player telemetry interface. A new lance status strip needs its own data review; the
armor display's name does not establish a read-only lance status feed.

### Layout, images and packs

`hud.zrd` does **not** place every piece. H `Hud::setup` reads a resolution block.
It reads MFD and TARGET position/size and TIMER position. `HudWeapons::read_layout`
and `HudEquipment::read_layout` read position/width. `HudCompass::read_layout` reads
tape/frame position. `HudGauges::read_layout` reads seven positions, then derives its
bars and labels from them. Radar, reticle, zoom placement, row spacing, diagram part
offsets, colors and data bindings are outside that layout table. See D sections 3 and 5.

The listed modes read their own blocks. With the any-resolution fix and a mode above
10, H `Hud::setup`, `pos` and `hud_anchor` read `V640x480` and apply left, center,
right and bottom anchors. This is already implemented; it is not a new pack feature.
Layout positions do not scale fonts or every drawing size.

A mod can supply a loose `zbd/hud.zrd` or replace the reader archive. See
[modding.md, Replacing][modding] and H `Hud::setup`. A malformed loose reader falls
back as documented there. [entry_archives.cpp][entries-cpp]'s `entries_cut_mod`,
`entries_merge` and `entries_laid_over` let imported reader archives combine by entry.
First ticked wins a shared entry. Two edits of `hud.zrd` still compete as a whole
entry; its keys are not merged. A whole archive laid in a mod by hand can hide lower
archives. This mechanism does not merge image archives by individual HUD sprite.

A mod can replace image artwork through the image libraries. T `image_get` calls
[zimg_texture.cpp][image-texture]'s `fetch_image`, then
[zimg_library.cpp][image-library]'s `find_in_list` and `load`. H's constructors ask
for the names below. Ordinary image mods need no HD HUD mode. The PNG files mentioned
in [modding.md, Replacing][modding] are archive-tool output; that is not evidence
that loose PNGs replace these HUD image lookups directly.

Mod tick state and multiplayer classification are different. A mod is selected per
entry. [mods.cpp][mods-cpp]'s `mod_file_is_gameplay` excludes image archives, PNG,
sound and other visual/audio files. It does not exclude `hud.zrd` or reader archives.
`mods_gameplay_hash` and [mp_mods.cpp][mp-cpp]'s `mp_mounted_part` compare changed
reader entries against the mounted base. A changed layout therefore counts today;
an image-only change need not. The Green HUD mentions in [modding.md][modding], under
mod conflicts and dependency versions, illustrate names and ordering. They do not
define a special HUD interface or prove every HUD-related mod counts as gameplay.

HD artwork follows P and G. Identity is a 64-bit FNV-1a hash: a number calculated from
logical width/height and RGB565 pixels, with transparent pixels zeroed. A filename is
16 lowercase hex digits plus `.rgba`. MW3H-v1 stores physical size, an authored UV
rectangle (the part of the texture used by the image), and RGBA pixels. P validates
size, dimensions, finite UVs, at most 256 images and 512 MiB decoded bytes per load.
G maps the native crop onto those UVs and keeps the native logical destination.

`tools/vulkan-hud/build_hires_pack.py`, `identity` and `main`, builds only the component
remakes with a matching resource name and logical size. It writes hash-named MW3H
files and a component/key manifest. It does not by itself install a `.mw3pack`.
[tools/vulkan-hud/README.md][vulkan-readme] and `prepare.py::build` describe an isolated
replay pass, including recorded inputs; they are not a live telemetry adapter.
[tools/hud-prototype/README.md][prototype-readme] describes a local HTML/Canvas
prototype with source components and vector candidates. Neither preview is a public
HUD contract or proof of native fidelity.

L validates a `prepared-ui-v1` registry and passes `--cc-hud-artwork`. The planner
accepts one HUD pack and one menu pack, first per kind. Thus the issue is right about
the normal launcher route, but **wrong about the runtime as a whole**: G's constructor
already accepts several artwork roots, merges per identity, keeps the first, and logs
conflicting roots. [mw3_main.cpp][main-cpp]'s argument parser accepts repeated artwork
flags. [test_gpu_hud.cpp][gpu-tests]'s `artwork_checks` checks first-winner pixels
and the conflict log. No semantic piece identity exists in that path today.

G `image` prefers a valid output-density text recipe, then matching HD artwork, then
native pixels. T `DrawTextA` copies text, font/style, line metrics, colors and clips;
`hud_text_image` rerasterizes with SDL_ttf at output density and fits native metrics.
It rejects stale recipes and handles supported text recoloring. This is not a
pack-authored text element system. The native CPU image remains for reads and effects.
G `framebuffer_write` and `finish` can compose that shadow for static, blur and other
effects; see [core-critical-hud.md, Resources and rendering][cc-hud].

The native launcher's settings have no dedicated original/enhanced HUD selector in
L `PlanningOptionsForSettings`: selecting UI packs forces enhanced HUD and text;
without them it leaves runtime saved choices alone. There is a separate
[ModProfilesWindow.cs][profiles-window], `InspectVisualChoices`, with a HUD catalogue
picker for the earlier external content-tool route. README decision 2 says that route
is not the pack system to extend. Do not describe its picker as schema 3 HUD support.

R already reads pack manifests and produces a content report. Contract text saying
the report is not built is stale. `content_report` emits report version `1.4` and
lists a UI binding as `game:mw3/ui`. It checks availability; it does not resolve HUD
artwork, enabled visual order or per-piece winners. `PackVisual::options` is stored
as JSON but has no typed HUD meaning. Contract 4, Kinds and their files, permits `ui`
on `game` with `registry` only. It deliberately leaves its inner format for later.

There is no pack parser for added HUD elements, value bindings, whole-piece hide,
scale or palette records in H, G, P or R. Existing native HUD keys can hide/cycle
pieces (D section 19); editing image pixels can recolor a sprite or make it empty.
Those are narrower than a pack-controlled piece style. Native colors, geometry,
visibility rules and bindings remain in the functions above. The issue's claim that
modders cannot recolor or hide anything is therefore too absolute.

## 2. Stable names for pieces and artwork

Keep piece names from the table above. Use lowercase words with hyphens. Where
`hud.zrd` has a block, its public equivalent is documented: MFD becomes `mfd`, TARGET
becomes `target`, GAUGES splits into four pieces. Public names stay stable if a class
or archive is renamed. The catalogue is an interface to existing game drawings, not
a hardcoded list of community pack names.

Recommend these artwork keys. Braces below expand to the closed sets stated here;
they are notation in this note, not pack wildcard syntax.

| Artwork key | Native image requested | Evidence |
| --- | --- | --- |
| `compass/tape` | `hud_compass` | H `HudCompass` constructor |
| `compass/frame` | `hud_compass_frame` | H `HudCompass` constructor |
| `speed/frame` | `hud_speed_frame` | H `HudGauges` constructor |
| `coolant/frame` | `hud_coolant_frame` | H `HudGauges` constructor |
| `jump-fuel/frame` | `hud_fuel_frame` | H `HudGauges` constructor |
| `heat/bar` | `hud_heat_bar` | H `HudGauges` constructor |
| `heat/meter` | `hud_heat_meter` | H `HudGauges` constructor |
| `heat/arrow` | `lab_toggler_green` | H `HudGauges` constructor |
| `reticle/{on,off,over,cant}` | `ret_{on,off,over,cant}` | H `HudReticle` constructor |
| `zoom/{off,on,over,cant}` | `hud_zoom{off,on,over,cant}` | H `HudZoomWindow` constructor |
| `status/light/{green,yellow,red}` | `hud_light_{green,yellow,red}` | H light users |
| `weapons/select` | `hud_weapon_select` | H `HudWeapons` constructor |
| `weapons/chain` | `hud_weapon_chain` | H `HudWeapons` constructor |
| `damage/background/{blue,red,green}` | `dmg_bg_{blue,red,grn}` | H `load_damage_set` |
| `damage/{part}/{band}` | `dmg_<part>_<suffix>` | H `kParts`, `DamageImages::set` |
| `target/arrow/{side}/{edge}` | Names described below | H `kArrows`, `HudTarget` |
| `radar/blip/{class}/{side}` | Names described below | Blip creators below |
| `waypoint/icon` | `hud_waypoint_icon` | `waynet_icons_ref` |
| `waypoint/dock-icon` | `hud_mfbwaypoint_icon` | `waynet_icons_ref` |
| `waypoint/arrow/{edge}` | `hud_navarrow_<edge>` | `waynet_icons_ref` |
| `waypoint/dock-arrow/{edge}` | `hud_mfbarrow_<edge>` | `waynet_icons_ref` |

- `part`: `head`, `ltorso`, `rtorso`, `ctorso`, `larm`, `rarm`, `lleg`, `rleg`.
  `band`: `blue`, `green`, `yellow`, `red`, `black`, with archive suffixes `blue`,
  `grn`, `yel`, `red`, `blk`. Shared damage keys dress both MFD and TARGET.
- `side`: `ally`, `enemy`, `other`. `edge`: `left`, `right`, `up`, `down`.
  Target arrow prefixes are `hud_allyarrow_`, `hud_enarrow_`, `hud_othererrow_`.
  Keep the archive typo inside the adapter, not the public name.
- Radar `class`: `mech`, `vehicle`, `turret`, `target`. Archive prefixes are
  `hud_mech_`, `hud_veh_`, `hud_turret_`, `hud_target_`, followed by side and `_sm`.
  Sources: M `mech_radar_blips_create`; [veh_basic_object.cpp][vehicle-cpp],
  `vehicle_markers_create`; [turret.cpp][turret-cpp], `turrets_load`;
  [zai_target.cpp][target-cpp], `targets_create`. A `object_blip` dispatches by class.
- Shared `status/light` keys dress radar, weapon and equipment lights. In version 1,
  changing one shared key changes all its uses. Per-consumer artwork would cost an
  extra draw-role identifier; defer it until a modder needs independent lights.

There is **no `radar/frame` bitmap** in H `HudRadar::update`. Its box, cone and
boundary are primitives. Panels, weapon recycle lettering, armor bars, target
triangles, lead circles, missile pixels and mine crosses also are not named static
artwork. Style them as pieces; do not invent image entries for them. Mission-map
bitmaps are data-selected in `MissionMap::load_image`, not a fixed HUD artwork set.
Keep them in a later map/environment contract so image scale cannot change map
calibration through a HUD pack.

D section 16 records absent `_blk` and `hud_othererrow_*` images in the shipped data;
T reports missing names and returns null. Reserve their keys, but do not make a null
draw visible merely because a pack supplies artwork. That could introduce a new
indicator. The source also corrects another old doc claim: waypoint/nav/MFB arrows
*are* loaded by `waynet_icons_ref` and used by `Waynet::hud_arrow`; the statement in
D section 16 that no HUD code asks for them is too broad.

### From a name to the next draw

Keep an adapter-owned table from public artwork key to native lookup name. When T
`image_get(name)` returns a texture, register its name and lifetime outside the
original `zimg::Texture` layout. G `image(source, ...)` can then ask for that label
and resolve the public key. Forget it on `image_release`/`free_image`; `made` must
clear stale records when an address is reused. A pointer indexes a lifetime record;
its numeric address is not a public identity. No pixel hash is needed for named
artwork. Changed base pixels from a mod still retain the requested image name.

The public catalogue maps known game roles only. A spelling not in the catalogue is
an authoring error. A known role with no native image is unavailable and falls back
to its native absence, with a named diagnostic. Do not guess by screen position,
dimensions or similar pixels. Dynamic text and generated panels never acquire an
artwork name by accident. Keep logical dimensions and crops from the native source;
texture density does not change the compass width or heat calculation.

Alternative: expose archive names directly. It needs less mapping but preserves
typos and storage details forever. Alternative: recover names from pixel hashes.
It requires original pixels and fails after a base-image edit. Choose the small
documented role table and capture lookup names at load time.

### Existing hash packs

Keep `prepared-ui-v1`, MW3H-v1 and repeated `--cc-hud-artwork` working unchanged.
Do not silently migrate their bytes or require the author to rebuild. For each draw,
walk the selected pack order. In each pack try a named binding first, then its legacy
hash binding; the first match across packs wins. Only legacy candidates need the
existing pixel identity calculation. A lower pack's named binding must not leapfrog
an earlier legacy match. Within one new pack, an explicit named binding wins its
legacy binding for the same draw, and the report warns about the redundant entry.

A legacy binding that stops matching after a base-image change stays a legacy miss;
keep native art and log the miss once. It cannot be reliably converted back to a
name without a trusted source mapping. `build_hires_pack.py` already writes
component/key metadata; a future exporter can add named output from that metadata,
after validating the catalogue. Preserve old filenames and original pixels locally.

## 3. Layout is visual; game decisions are not

Recommend visual move, uniform scale, hide and recolor for panel pieces. They stay
outside the multiplayer match hash. Use the effective native layout, including an
enabled mod's `hud.zrd`, as the starting point. Pack layout is a drawing transform
applied after it; it does not mount or rewrite a reader entry. Existing layout mods
continue to count under today's mod rules. Do not make arbitrary `hud.zrd` files
hash-exempt: that would change existing semantics and invite future reader fields
to cross the boundary without review.

H `HudWeapons::layout` also places equipment. H `HudObjectives::data_update` follows
the message panel. Give each output group its own transform after these native
relationships run. Never feed transformed positions back into those calculations.

| Piece family | Version 1 permissions |
| --- | --- |
| Compass, gauges, timer, weapons, equipment | Move, scale, hide, recolor. |
| MFD, target panel, objectives, messages | Same, after all of each group's passes are covered. |
| Radar | Same, only as a transform of the complete radar/map drawing and clip. |
| Reticle, target/waypoint markers | Tint, hide, size around the native point; no moved point. |
| Zoom | Artwork/tint only initially; no viewport move, scale or hide override. |
| Command panel, chat | Reserved; unchanged in version 1. |

Recolor means a fixed map of documented drawing roles, such as panel background,
text, ally, enemy, neutral, warning and critical. Preserve the distinction between
damage and warning states. Static artwork uses a fixed multiplicative tint. A new
palette cannot override data-dependent state selection. No color-based conditional
logic, custom flashing or alert thresholds in version 1.

Keep these decisions in gameplay: target discovery and validity; team relation;
sensor range and passive/active rules; lock acquisition and timers; weapon/group
selection; lead computation; aim rays; hit tests; zoom state, camera field of view
and its control effects; equipment availability; damage and jamming; mission status.
H `HudReticle::aim_state` writes the weapon manager's lock flag and plays sounds.
M `hud_handoff` aims weapons at `reticle.aim_point`. H `HudTarget::over` tests a native
shape/circle. These are concrete reasons why simply moving objects or skipping their
updates would change play. D sections 10, 12, 14 and 19 document these relationships.

Hiding suppresses presentation only. It never calls native `hide`, changes active
flags, cancels timers or stops updates. Moving the drawn reticle away from the aim
point would mislead the player; reject such placement. Scaling an indicator never
enlarges its native hit area. Extra HUD elements inherit power, death, mode, sensing
and damage interference limits. A clean duplicate must not bypass a jammed display.

Transforming only G's image quads is insufficient. Text, polygons, clips, transparent
3D panels and view images must move together. Damage static currently touches the
CPU canvas. Capture and replay the affected piece, including its static, or leave
that transform unsupported with a report problem. Do not silently drop the static
or replace a whole layer with an untransformed CPU shadow. Support a piece only once
all its paths pass the same checks.

Alternative: mutate native layout objects. It is smaller but risks aim hit tests,
camera rectangles and future upstream changes. Alternative: allow only image swaps.
It is safest but cannot meet modular layout. Choose presentation transforms with
explicit limits, introduced piece by piece.

## 4. Data-only elements

A value provider is runtime code that gives a named, read-only display value. A pack
chooses from its fixed list. The provider returns data plus availability and display
limits. It never exposes mech pointers, offsets, arbitrary object fields or a query
over all entities. Take one copied snapshot after the native HUD's updates each
frame; drawing must not update gameplay a second time. M `viewed_hud` excludes arena
bot HUDs from spectator control. Keep that guard; do not create snapshots by making
every mech's HUD run. Finalize the copied values after `program_hud_update` completes;
collect interference with the later static pass before drawing added elements.

### Initial value list

The following is the complete proposed version 1 list. `[]` means a bounded list
row, not a pack expression. Values marked as bars expose the native displayed step,
not the underlying float. They may only drive bars. Text values are already formatted
by the runtime. The source functions here are H or A from the evidence list.

| Value name | Shape and permitted display | Source |
| --- | --- | --- |
| `player.speed` | Number, km/h, one decimal | `Hud::data_update`, `set_speed` |
| `player.throttle` | Signed displayed bar step | `set_throttle`, `controls_throttle_target` |
| `player.heat` | Displayed heat-bar step | `Hud::data_update`, `set_heat` |
| `player.heat-forecast` | Displayed arrow step | `set_heat` |
| `player.coolant` | Displayed eased bar step | `set_coolant`, `coolant_shown` |
| `player.jump-fuel` | Displayed bar step; absent without jets | `set_jump`, `mech_jump_fuel` |
| `mission.clock` | Existing formatted clock text | `Hud::data_update`, A `mission_time` |
| `radar.range` | Existing formatted range text | `HudRadar::update`, `mech_sensor_range` |
| `target.name` | Existing first target line | `HudTarget::update_texts` |
| `target.description` | Existing second line, including range/part | `HudTarget::data_text` |
| `target.ally-name` | Existing third line | `HudTarget::data_text` |
| `target.range` | Number with native range rounding and unit | `contact_distance`, `data_text` |
| `aim.label` | Existing zoom name/range text; only while shown | `HudZoomWindow::place_camera` |
| `aim.state` | Existing on/off/over/cant state | `HudReticle::aim_state` |
| `weapons[]` | Up to 16 rows; fixed fields below | `HudWeapons::layout`, `looks` |
| `equipment[]` | Up to 16 rows; fixed fields below | `HudEquipment::data_update` |
| `objectives.lines[]` | Visible text and status, existing order | `HudObjectives::fill` |
| `messages.lines[]` | Visible messages, existing order | `MessagePanel::update` |

All of these can duplicate original information **only with the following limits**.
`player.speed` follows the HUD formula, including its direction behavior, not velocity.
Heat uses the level capped at 1 from `heat / 1.5`; forecast uses the displayed
`level + rate` arrow. Coolant uses the eased result, not raw `Mech::coolant`.
Preserve the source bar's native discrete steps before scaling, so a longer bar
cannot reveal extra precision. Heading remains the existing compass piece; version 1
offers no standalone heading value. H `HudCompass::set_heading` scrolls a bitmap,
which is not a source for a numeric bearing.

`target.range` is ceiling metres through 1000 m and two decimal km beyond it, as H
`data_text` shows. No extra digits. Require the same selected contact and visible
target text; absence gives no value. `aim.label` retains the zoom's own rules and
one-decimal range, rather than making that range available with zoom closed.
`aim.state` must not expose the internal lock countdown or distinguish states the
native indicator does not distinguish.

`weapons[]` exposes `name`, `ammo` (absent for the native -1 sentinel), `recycle`
(native bar step), `condition` (the existing light band), and `mark` (none, select,
chain). Sources are H `HudWeaponLine::refresh_line` and A `weapon_name`,
`weapon_ammo`, `weapon_recycle`, `weapon_damage`, `weapon_enabled`. Keep native
group order, row cap and visible rows. Do not export raw damage, timing or a weapon
outside that list. `equipment[]` exposes `name`, the existing light band and optional
AMS `ammo`; H `HudEquipLine::set_item`, A `equipment_name`, `mech_ams`, `mech_f`
and `mech_part_count` supply them. No raw MASC timer.

Objectives and messages are read from the current drawn lines. Opening a pack must
not call `fill` to disclose unrevealed objectives. Network scores remain inside the
native objectives/scores piece; an independent scoreboard element needs a separate
review. Each value inherits the source's native visibility, mode and interference.
Pack-only hide does not make a source unavailable. It suppresses that source's
presentation; its permitted duplicate may remain in the replacement layout.

Some useful values exist in code but would give **new information** if exposed:

| Candidate | Evidence | New information; recommendation |
| --- | --- | --- |
| Raw heat or precise heat rate | A `mech_f`; H `Hud::data_update` | Yes; reject in v1. |
| Raw coolant or jet fuel number | A `mech_f`, `mech_jump_fuel` | More precision; reject. |
| Target structure percentage | A `part_internal`; H `set_level` | More than color bands; reject. |
| Numeric bearing | A `mech_forward`; H `set_heading` | More than the tape; reject. |
| Hidden/unsensed enemy list | A `radar_unsensed`, `radar_all` | Bypasses sensing; reject. |
| Lock countdown, intercept time | H `aim_state`; M `lead_point` | Hidden internal values; reject. |
| Always-visible zoom range | H `HudZoomWindow::place_camera` | Bypasses zoom visibility; reject. |
| Full lance status strip | `PocketPanel`, `LanceDisplay` | Feed/limits unproven here; defer. |

The extra-precision classification is a design judgment from these sources, not a
claim of a multiplayer exploit measured in a run. The exact displayed-step adapter
still needs fixtures for each admitted value. Until those exist, it is unavailable.

### Elements, placement and order

Allow five element types:

- `image`: one declared MW3H resource, or a fixed image for each `aim.state` enum.
- `bar`: one permitted displayed bar value, fixed direction, fill and background.
- `number`: `player.speed`, `target.range` or an admitted ammo count, using the
  provider's format. No author-supplied printf strings or extra precision.
- `text`: fixed UTF-8 text or one formatted text value. A fixed prefix/suffix is
  allowed within the length limit; no markup or string substitution language.
- `list`: a fixed row template over one admitted list. Only its documented fields
  may be used, with a row cap of 16 for weapons/equipment and 25 for text lists.
  Keep source order. No sorting, filtering, aggregates or queries.

Do not add a generic expression engine. Clamp, unit conversion, rounding and enum
selection belong to the provider or element type. Packs cannot combine two values,
compare numbers, keep history, invent thresholds, call functions or run scripts.
Reuse the original compass piece for a tape; no sixth generic chart/tape type in v1.

Use logical units based on 640 by 480. An element chooses one of nine viewport
anchors: left/center/right crossed with top/center/bottom. `offset` is a signed
two-number distance from that anchor. `pivot` chooses the corresponding point of
the element's rectangle. At native canvas size W by H, offsets and dimensions stay
logical; anchors alone follow W and H. Output scaling then uses one uniform factor,
`min(output_width / W, output_height / H)`, with centered letterboxing. Texture
density and text raster density follow output pixels, independently of logical size.
This proposed pack rule does not change H `hud_anchor` or original-mode resolution
behavior. A player HUD-size factor scales offsets and sizes about each anchor.

Allow `native` placement for an existing piece: omitted placement keeps its native
origin, including animation. An explicit anchored placement applies the difference
between its native reference origin and the chosen origin to every emitted command.
Use the complete panel rectangle as reference; keep child positions relative to it.
World markers always retain their projected point and edge clipping. Clip each
piece/element to the logical viewport. Reject nonfinite values, nonpositive sizes,
scale outside 0.5-2, and rectangles wholly outside the viewport. Resize recomputes
anchors. Partly clipped rectangles are valid and named as clipped in diagnostics.

Keep native draw order for existing pieces, including the passes in H `draw3d` and
`update`. Do not offer arbitrary reordering of those pieces in v1. Added elements
choose `under-hud` or `over-hud` and an integer `order` from 0 to 255. Under draws
after the world and before the first native HUD pass; over draws after the HUD and
its static, before command/chat input overlays and pause UI. Sort within a layer by
`order`, selected pack rank, then element id. Apply the source's interference to
duplicates even when they draw above native static. No depth testing against the
world and no writes to world depth. Duplicate elements cannot be clickable.

Unavailable is distinct from zero. A number/text may hide or show the literal `--`;
bars, state images and list rows hide. Static decorative images need no value.
No target, missing jets, power-off, unseen contact, removed weapon and mission end
clear the snapshot immediately. Never freeze the last target value. Unknown value
names are pack errors, not a stream of zeroes.

## 5. Fairness and multiplayer

There are three reasonable policies for new information:

1. Permit all local read-only fields as visuals. It is easy to implement and costs
   fair multiplayer: clients can reveal information other players cannot see.
2. Disable new-information elements in multiplayer. It preserves the visual-only
   hash rule, but packs change behavior between modes and need prominent reporting.
3. Require new information to be granted by a gameplay payload, with the same grant
   agreed by all players. It supports custom matches but needs a reviewed `mod.txt`
   capability, its hash semantics, lobby UI and denial tests.

Choose option 3 for future extensions, and admit **none of those extensions in v1**.
This keeps today's settled rule: visual-only packs never count toward multiplayer.
New information must be declared in ordinary gameplay content and ticked for `mp`;
a visual dressing that grant uses `needs_gameplay: true`. A visual flag saying
`needs_gameplay` alone is not a grant. The runtime must verify the named gameplay
capability. Contract 1's section-presence rule and today's file-based multiplayer
hash are not interchangeable; the future grant must actually contribute to the
mounted match check, even when no other gameplay file changes.

Option 2 is a possible interim single-player feature but doubles the behavior a
modder must explain. Do not add it in this contract. Unknown or disallowed values
leave the element unused, with a problem. Peers do not download packs or execute
pack code through this design. Identical game grants may use different visual
artwork or layout; visuals still do not count. Enforcement is an interface boundary,
not a claim that a local client can be made tamper-proof.

## 6. Combining packs and showing the result

Use the player's existing enabled visual-pack order. Do not sort by pack id to choose
winners; sorting in the content report is only for stable display. Resolve three
separate kinds of key:

- Artwork: public artwork key; legacy matches follow the draw rule in section 2.
- Layout: public piece name. First definition wins the **whole piece record**.
  Its omitted fields mean native defaults, not values from the losing pack.
- Element: `<pack-id>/<local-id>`. Local ids use lowercase letters, digits, `_` and
  `-`, at most 32 characters. A pack may replace another pack's element only with an
  explicit full id and a dependency on its owner. First definition wins the whole
  element. A replacement cannot widen the value permissions of the replaced element.

Different pieces and different element ids combine. Duplicate local ids inside one
pack are errors. Missing dependencies leave only dependent records unused where
possible. A broken pack remains excluded and named, as contracts 1-3 require.
Validate a candidate before it can claim a key. A failed asset decode falls through
to the next valid candidate, then native drawing, and names the rejected candidate.
It must not turn startup into a blank HUD. Diagnostics distinguish pack validation
from GPU/device failure; a renderer failure still fails visibly.

Example: pack A dresses `compass/frame`; B moves `compass` and dresses `heat/meter`;
C also moves `compass` and adds `c/heat-copy`. A and B combine. B's compass placement
wins C's. C's element still draws if its provider is available. A layout record for
`heat` does not block another pack's `heat/bar` artwork.

Extend contract 3 to list each record under `adds.visuals`, with stable names such as
`hud/artwork/compass/frame`, `hud/piece/compass` and `hud/element/c/heat-copy`.
Report both winner and loser, their source ids, key, reason, and fallback order.
Proposed reasons include `hud-shadowed`, `hud-name-unknown`, `hud-value-forbidden`,
`hud-piece-unsupported`, `hud-slot-unavailable`, `hud-resource-invalid` and
`hud-mode-original`. The contract PR must define codes, severities and examples;
these names are proposals, not current problem codes.

Today's R report has no selected entry or visual toggles. Add an optional read-only
selection context: HUD mode, ordered enabled pack ids, entry and single/network game
mode. The launcher passes the same context to report and launch, for example through
new repeatable `--cc-hud-pack <id>` arguments beside `--cc-hud`. Define report-side
entry arguments separately from startup so reporting never mounts content or edits
ticks. Keep the no-context report as an inventory; label resolution unavailable.
Raise the report's minor version for new fields and check reader compatibility.
Preserve `used`'s existing availability meaning; add explicit selected/winner fields.

The new HUD profile requires bounded reads of registry JSON. This extends today's
report beyond manifest/file metadata; say so in the contract and enforce byte/record
budgets. Do not decode textures or hash large packs just to draw the launcher list.
Legacy registries can report identity winners, but a semantic-key collision with a
legacy hash is known only when the native image is drawn. Mark that result pending;
the runtime's active HUD status/log supplies the actual winner after lookup. Do not
invent a name-to-hash mapping in the launcher.

Show the player `Original HUD` or `Pack HUD`, enabled order and an expandable
`In effect` list: `Compass artwork: A; layout: B; extra heat: C`. Show exclusions
and original-mode inactivity. Keep the same summary in the game's HUD settings/status
view and launch log. A pack installed or available is not necessarily in effect.
Changing selection should apply at the next mission start initially; this avoids
mid-frame resource replacement and multiplayer grant changes.

## 7. Keeping the original HUD faithful

With no HUD pack and `--cc-hud original`, bypass all new HUD resolution, snapshot,
style and element work. Preserve the native draw commands, images, text, clips,
update calls, random calls and floating-point state. Installed packs must not change
this path. Selecting original mode also leaves selected HUD packs inactive.
[sdl_platform.cpp][sdl-platform]'s `SdlScreen2D` constructor already clears artwork
and disables enhanced text for the original in-mission path. It may still create
a GPU HUD helper for menu work; helper existence alone is not evidence of an
enhanced mission HUD.

The requirement is pixel-for-pixel original output under the same supported game
data, resolution, font, render and fix settings. Existing optional fixes, modern
filtering and any-resolution behavior must be held constant and recorded. Do not
claim that disabling a pack removes an unrelated existing fidelity difference.
Keep two distinct checks:

1. **No regression from this feature:** compare old and new native command traces and
   CPU canvas bytes with no pack/original; repeat with packs installed but inactive.
   Require exact equality. Include RNG state, aiming/lock state and call order, power
   transitions, MFD modes, no target, missing images, static and mission teardown.
2. **Original fidelity:** compare matched original/native frames and traces using
   lawful local inputs, including all supported classic resolutions and optional-fix
   settings. Any pixel difference must be explained or fixed before claiming parity.
   Keep those inputs and captures local. No original executable is a shipping fallback.

Extend existing tests rather than create a parallel verifier. D section 9 describes
`tests/differential/test_hud.py` and `probe_hud.cpp` field/call comparisons; D sections
10-27 name narrower aim, static, maps, objectives and power checks. G's
`test_gpu_hud.cpp::artwork_checks`, `drawing_checks` and `text_checks` cover MW3H,
legacy identity/conflicts, draw ownership/order, clips, shadow and optional local-font
paths. Their existence does not prove this proposal. Named artwork, piece transforms,
data availability and original bypass need new cases in those suites. Live Vulkan
comparisons and cross-platform qualification remain separate acceptance work.

## 8. Required changes and proposed contract text

### Renderer and original-game seams

Put pack loading, resolution and data-element code in `src/upgrades/hud/` and the
presentation adapter in `src/frontend/core_critical/`. These are new host features.
Keep original structs and simulation semantics intact. The following is the proposed
function edit list; it is not permission to rewrite all of H.

| File/function family | Original-game mirror? | Proposed change |
| --- | --- | --- |
| H `Hud::update`, `draw3d` | Yes | Optional draw-group boundaries, no skipped update. |
| H `HudRadar::update`, `update_contacts` | Yes | Radar scope, including nested blips/map. |
| H `HudGauges::update` | Yes | Four child group scopes, preserving order. |
| H `HudCompass::update`, `HudWeapons::update` | Yes | Piece scopes only. |
| H `HudEquipment::update`, `HudObjectives::update` | Yes | Piece scopes only. |
| H `HudMfd::update`, `draw3d` | Yes | Matching MFD scopes across both passes. |
| H `HudTarget::update`, `draw3d` | Yes | Separate panel and world-marker scopes. |
| H `HudTarget::track`, `triangle` | Yes | Tag marker output without changing projection. |
| H `HudReticle::update`, `HudZoomWindow::update` | Yes | Tag output; keep timers/state. |
| H `Hud::static_tick` | Yes | Attribute fills to groups; preserve RNG/effect calls. |
| `MessagePanel::update`, `message_panel_draw` | Yes | Scope text/panel output together. |
| `Waynet::hud_arrow`, `waynet_arrow_draw` | Yes | Tag waypoint output; keep edge rules. |
| A `program_hud_data`, `program_hud_update` | Port wiring | Copy snapshot once per frame. |
| A `ProgramHudHooks::view_draw_node`, `mfd_view` | Port wiring | Capture panel views. |
| T `image_get`, `image_release`, `free_image`, `made` | Host service | Track names and lifetimes. |
| T `texture_free` | Host service | Drop labels on every texture-free path. |
| G constructor, `image`, `pixel`, `span` | Host renderer | Resolve names; apply group transforms. |
| G `resolved_region`, `finish`, `cancel` | Host renderer | Own groups; keep effects/order. |
| P `load_hud_artwork` | Host loader | Keep legacy; add separate named-resource entry. |

Where a wrapper scope around a caller covers the whole piece, prefer it over an edit
inside the mirrored function. H `setup`, `pos`, `hud_anchor`, all `read_layout`
functions and gauge setters need no semantic change. M `player_frame`, `hud_handoff`,
`aim_at_point`, `lead_point` need no behavior change. Do not add pack branches to
`HudReticle::aim`, `aim_state` or `HudTarget::over`. The adapter reads/copies their
results, under tested display limits. Document any necessary extra seam before coding.

Add optional drawing metadata through the 2D observer/host boundary, as a side
channel, without changing texture or HUD binary layouts. Existing named image loads
need no edits to every HUD constructor or to blip creators. Tag generated drawings
by piece at draw time, since a shared texture pointer cannot name a consumer.

For view panels, compose their existing rendered view into the transformed rectangle;
do not move a gameplay camera or its native window to implement layout. If rendering
cannot isolate that view yet, keep MFD/TARGET layout unsupported until it can. Keep
zoom's camera and viewport untouched. Preserve copied resources, crop-to-UV mapping,
premultiplied alpha, depth isolation and FP restoration. Cover CPU-shadow fallbacks,
captures, render-thread ownership, cancellation and mission resource release.

This can deliver named artwork, pack order and simple gauge layout with almost all
new code outside mirrored files. Complete radar and 3D panel transforms need the
extra pass boundaries above. A generic image-blit observer alone cannot implement
them faithfully.

### Proposed addition to contract 4

Keep `kind: ui`, `target: game:mw3`, `files: {registry: ...}`. Add a typed
`options.hud_profile: modular-hud-v1`. It selects a bounded, versioned registry for
the in-mission HUD only. Without it, retain the legacy registry meaning. Do not
silently reinterpret menu or `prepared-ui-v1` content.

Alternatives: add `hud-artwork`, `hud-layout` and `hud-element` kinds, which gives
clear top-level dispatch but duplicates target/file rules; or leave arbitrary JSON
in `options`, which is easy now but cannot catch mistakes consistently. Choose one
typed UI profile, with three separately resolved record tables inside its registry.

Proposed text for that later contract PR:

> A UI binding may select `modular-hud-v1` in `options.hud_profile`. Its registry
> defines named artwork, whole-piece style records and named data-only elements.
> All keys and value names follow the published HUD catalogue. Records resolve
> separately in selected pack order, first valid record wins. A record never changes
> gameplay state or exposes information outside its value provider's display limits.
> Original HUD mode bypasses these records. Existing UI registries remain supported.

The new profile's allowed options must be closed and typed. Reject unknown fields,
duplicate records, unknown names, disallowed type/value pairs and nonfinite numbers.
At install, all referenced paths must be declared in the pack file table and pass
contract 1's path, link, hash and data-only rules. Registry paths do not introduce
new filesystem roots. Proposed bounds: 1 MiB registry, 256 artwork records, 32 piece
records, 64 elements per pack, and 256 active elements total. Reuse P's 8192 texture
dimension and 512 MiB decoded-image ceiling as a **total selected HUD** ceiling,
rather than multiplying it by the number of packs. Bound text to 512 UTF-8 bytes per
field and 4096 generated draw commands per frame. Exceeding a bound excludes the
offending record/pack deterministically and reports it, without hiding the base HUD.

Example `pack.json` binding fragment, **proposed, not valid HUD support today**:

```json
{
  "visuals": [
    {
      "target": "game:mw3",
      "kind": "ui",
      "files": {"registry": "ui/hud.json"},
      "options": {"hud_profile": "modular-hud-v1"}
    }
  ]
}
```

The usual identity, compatibility and complete `files` table are omitted from this
fragment. That table must include `ui/hud.json` and each image, with real byte sizes
and SHA-256 values; the images declare `format: MW3H-v1`. No placeholder hashes are
installable. The eventual pack builder supplies the table.

Example registry fragment for `clear-gauges`, also proposed:

```json
{
  "schema_version": 1,
  "profile": "modular-hud-v1",
  "artwork": {
    "compass/frame": {"image": "ui/compass-frame.rgba"},
    "heat/meter": {"image": "ui/heat-meter.rgba"}
  },
  "pieces": {
    "speed": {
      "anchor": "right-top",
      "pivot": "right-top",
      "offset": [-16, 180],
      "scale": 1.25,
      "hidden": false,
      "palette": {"text": "#40ff40ff"}
    }
  },
  "elements": [
    {
      "id": "heat-copy",
      "type": "bar",
      "value": "player.heat",
      "anchor": "left-bottom",
      "pivot": "left-bottom",
      "offset": [20, -24],
      "size": [100, 8],
      "direction": "right",
      "fill": "#40ff40ff",
      "background": "#00400099",
      "layer": "over-hud",
      "order": 20,
      "unavailable": "hide"
    }
  ]
}
```

Colors are straight RGBA in `#rrggbbaa`; the loader premultiplies once. Each registry
table may be empty, but at least one must hold a record. Omitted piece fields retain
native placement, scale 1, visible presentation and native colors. This heat bar
duplicates the native displayed steps and interference. It is not a numeric raw
heat readout. A range element could instead choose `type: number`,
`value: target.range`, `unavailable: placeholder`; its precision is runtime-owned.

Use full ids for explicit element replacement, for example
`"replaces": "clear-gauges/heat-copy"`, alongside that pack's normal dependency.
The resulting key remains the replaced element's id. Do not permit chains to evade
the dependency or data limits. Resolve replacements against the original owner's
declared element, then apply first-wins order; report a cycle as invalid.

This is an additive profile: propose minor version rises for contracts 1 and 4 and
a schema change in the contract PR, followed by checker support. Old readers reject unsupported
profile requirements visibly. Set the new pack's minimum engine version to the
first supporting release; also enforce profile support at runtime. Contract 3 needs
the record and context fields in section 6. Contract 2 needs the selection handoff
specified, without creating a second copy of gameplay ticks. None is changed here.

## 9. Tasks in dependency order

Each numbered item is one proposed PR. The numbers are in the dependency order as
first written. The agreed order, and corrections to tasks 1, 2, 4 and 6, are in
[Owner direction](#owner-direction-2026-11-28); read that first. Contract work comes
first. All fixtures use authored images and values. Private original comparisons
remain local. Checks named here must be run by the implementation tasks; none ran
for this note.

The current [workstreams](workstreams.md) do not assign `src/upgrades/hud/`, SDL
renderer seams, mirrored HUD seams or `tools/vulkan-hud/` to a stream. Agree narrow
ownership extensions before implementation: C owns the HUD adapter, those runtime
seams and their existing tests; E owns the HUD exporter alongside Mod Tools. Keep
the runtime seam and loader changes in separate PRs as listed. The owner agreed this
division on 2026-11-28; task 2 records it in `workstreams.md`.

1. **A: agree the named-artwork contract and shared examples.** Amend contracts 1-4
   as needed, schemas and example packs only. Define names, profile support, limits,
   conflict/context report fields and the problem codes for named artwork. Layout and
   elements get their own contract PRs later (see Owner direction): the layout
   contract before task 9 and the element contract before task 15. Include a valid
   named-art pack, a legacy pack and a broken case per rule. Check schema
   acceptance/rejection against those examples; keep old pack examples valid. Obtain
   affected-stream review under the existing contract-change rule.
2. **A: record HUD ownership.** Amend `workstreams.md` with the narrow folder and test
   assignments above. Check that every task below has one owner and no competing writer.
3. **A: extend the pack checker.** Implement the new profile's typed registry checks
   in `tools/packs/`, against task 1's fixed contract and fixtures. Run pack-contract
   checks, including unchanged legacy cases. This gives authors validation, not live HUDs.
4. **C: load and resolve HUD records.** Add bounded registry reads, selected order,
   name catalogue, dependencies and whole records. Test against A's fixtures, bad
   paths, duplicate keys, unsupported profiles and deterministic winners. Extend
   manifest/report tests. No drawing or original-game changes.
5. **C: carry image names to the GPU HUD.** Add host lifetime metadata and named
   lookup, with ordered legacy fallback. Preserve MW3H validation and all old flags.
   Test in `test_gpu_hud.cpp`: changed base pixels, shared use, crop, stale pointers,
   first wins, legacy-before-named and native absence. Include original bypass cases.
6. **C: connect pack selection and HUD report details.** Wire the resolver into native
   startup and read-only contextual reporting. Test identical report/launch order,
   inactive original mode, no context, legacy pending results and broken-pack fallback.
   **First usable modder result:** an authored schema 3 pack can replace
   `compass/frame` by name, from a checked library folder selected with runtime arguments.
   It combines with another pack's heat artwork without source pixels or a hash tool.
7. **D: show native HUD selection and winners.** Add explicit original/pack mode,
   ordered HUD pack selection and report-backed In effect details. Stop deriving HUD
   content from registries in the planner for this new profile; retain old compatibility.
   Test launch requests, UI selection persistence, conflicts and original-mode launch.
8. **E: export named artwork.** Add a public catalogue-based exporter; retain old hash
   output as an explicit legacy option. Test with authored MW3H fixtures and A's pack
   checker. Do not require an original image merely to name a new compass frame.
9. **C: group simple 2D pieces.** Add no-op scopes for compass, gauges, timer, weapons
   and equipment. Test command order and unchanged native state with scopes inactive.
   Test gauge hide while lock, weapon refresh and timers still run. No layout feature
   is accepted by a piece until every primitive it uses is scoped.
10. **C: transform simple pieces.** Implement anchor, uniform scale, fixed palette,
   clipping and presentation-only hide in the renderer adapter. Test authored cases
   at 640x480, classic sizes, 16:9 and ultrawide, plus resize and output density.
   Compare original/no-pack commands and pixels exactly; verify CPU-shadow effects.
11. **C: group complex pieces.** Add pass attribution for target panel/markers, MFD,
   radar/map, messages, objectives and static. Test native call/RNG order, mode changes,
   map and jam paths against existing HUD fixtures. Leave transforms disabled here.
12. **C: compose MFD and TARGET panels.** Isolate their existing view images and static,
    then admit panel layout. Test 2D/3D alignment, clips, camera/hit-test invariance and
    cancellation. Require matched local Vulkan runs before advertising panel transforms.
13. **C: compose radar and map.** Transform the full radar group and its interference,
    keeping map calibration and native contact decisions. Test map/normal/zoomed modes,
    static, boundaries and markers, including matched local Vulkan runs.
14. **C: finish text panels and marker styling.** Admit messages/objectives layout and
    marker size/tint/hide. Test panel animation, score columns, original draw order,
    world anchors, edge clipping, native hit tests and matched local Vulkan output.
15. **C: provide display-limited values.** Add copied snapshots with explicit absence,
    native rounding/steps, visibility and interference. Test all admitted values and
    forbidden candidates, target removal, jets absent, power/death, weapon changes
    and mission teardown. Use existing HUD source fixtures as the comparison, not
    synthetic values asserted to be original output.
16. **C: draw data-only elements.** Add the five types and bounded lists with fixed
    ordering. Test invalid type/value pairs, no extra precision, placeholders, budgets,
    dependency replacements and jammed duplicates. Verify no simulation/RNG changes
    and visual-only multiplayer hashes unchanged. Multiplayer grant extensions remain
    a separate future B contract/runtime task, not part of this PR.
17. **F: publish modder recipes.** Write named artwork, piece layout and safe element
    guides from the shared examples. A new reader must build each using the checker
    and runtime report, without knowing native image hashes or code addresses.
18. **G: run combined acceptance.** Use two HUD packs, a competing piece and an
    existing gameplay mod. Check launcher install/order/report, native drawing,
    original reset, no target, death/power, multiplayer mismatch rules, mission change
    and uninstall. Separate authored-fixture results, live native captures and
    original comparisons. Record remaining platform/fidelity limits before release.

## 10. Decisions for the owner

The owner agreed decisions 1, 2, 9 and 10 on 2026-11-28. Decisions 3 to 8 stay open
until the layout and element contracts are written.

1. **Should named artwork be the first usable slice?** Recommend yes, through task 6.
   It removes the pixel-hash authoring dependency with few original-game seams.
   Starting with full layout takes longer because effects and 3D views must follow.
2. **Should `ui` gain a typed HUD profile or should HUD get three new kinds?**
   Recommend the typed profile. It keeps the settled target and registry shape.
   Separate kinds make dispatch more explicit but add repeated schema/tool rules.
3. **Should visual packs move, scale, hide and recolor pieces?** Recommend yes, under
   section 3's limits, without changing the match hash. Editing native objects would
   cost less initially but risks aim, lock and camera behavior. Retain existing
   `hud.zrd` mods and their current classification.
4. **Should new information be allowed in a visual-only pack?** Recommend no. Allow
   only the display-limited list in v1. Later require an actual gameplay grant for
   new information. A single-player-only exception is cheaper than grants but makes
   packs behave differently online and adds another policy for authors to support.
5. **Should layout records merge field by field?** Recommend no: first wins the whole
   piece, artwork separately. Field merging permits more mixing but can produce an
   unintended combination no author tested. Explicit element replacement needs its
   owner's dependency and stays first-wins.
6. **Should shared lights and damage art be independently skinned per consumer now?**
   Recommend shared keys in v1. Per-consumer art is useful, but adds scope identities
   to every shared draw. Add it later as an optional catalogue extension with tests.
7. **Should packs change reticle/zoom positions or native piece order?** Recommend no
   in v1. Keep projected points, zoom behavior and native pass order. Allow bounded
   indicator size/tint/hide and two ordered layers for added elements. Broader freedom
   needs additional camera, hit-test and composition rules.
8. **Should values expose raw numbers or the existing displayed information?**
   Recommend displayed values and precision. Raw floats simplify the provider but
   expose more than the original bars. A numeric heat percentage and lance strip
   should wait for separately reviewed gameplay/data permissions.
9. **Should the launcher show one active HUD pack or a resolved list?** Recommend the
   resolved per-piece list from the runtime, with legacy matches marked pending
   until drawn. A single pack name is simpler but becomes false when packs combine.
10. **Should C and E receive the narrow folder extensions in section 9?** Recommend
    yes, agreed with affected streams before runtime work. A separate HUD workstream
    is possible but adds another ownership boundary for this small renderer adapter.

[hud-cpp]: ../../runtime/mw3-re/src/mech3/hud.cpp
[hud-h]: ../../runtime/mw3-re/src/mech3/hud.h
[app-hud]: ../../runtime/mw3-re/src/mech3/app_hud.cpp
[mech-hud]: ../../runtime/mw3-re/src/mech3/mech_hud.cpp
[gpu-cpp]: ../../runtime/mw3-re/src/frontend/sdl/gpu_hud.cpp
[gpu-h]: ../../runtime/mw3-re/src/frontend/sdl/gpu_hud.h
[prepared-cpp]: ../../runtime/mw3-re/src/platform/prepared_hud.cpp
[prepared-h]: ../../runtime/mw3-re/src/platform/prepared_hud.h
[text-host]: ../../runtime/mw3-re/src/frontend/sdl/sdl_twod_host.cpp
[planner]: ../../tools/remaster-launcher/mw3_re_launch.py
[ui-pack]: ../../tools/mw3-remaster-launcher/Core/UiPack.cs
[runner]: ../../tools/mw3-remaster-launcher/Core/NativeGameRunner.cs
[launch-request]: ../../tools/mw3-remaster-launcher/Core/Mw3ReLaunchRequest.cs
[manifest-h]: ../../runtime/mw3-re/src/upgrades/mods/pack_manifest.h
[manifest-cpp]: ../../runtime/mw3-re/src/upgrades/mods/pack_manifest.cpp
[report-cpp]: ../../runtime/mw3-re/src/upgrades/mods/content_report.cpp
[hud-doc]: ../../runtime/mw3-re/docs/hud.md
[hud-plan]: ../../runtime/mw3-re/docs/hud-plan.md
[cc-hud]: ../../runtime/mw3-re/docs/core-critical-hud.md
[modding]: ../../runtime/mw3-re/docs/modding.md
[map-cpp]: ../../runtime/mw3-re/src/mech3/mission_map.cpp
[armor-h]: ../../runtime/mw3-re/src/mech3/armor_display.h
[debrief-cpp]: ../../runtime/mw3-re/src/mech3/debriefing.cpp
[messages-cpp]: ../../runtime/mw3-re/src/mech3/message_panel.cpp
[waynet-cpp]: ../../runtime/mw3-re/src/mech3/mech_waynet.cpp
[pocket-cpp]: ../../runtime/mw3-re/src/mech3/pocket_panel.cpp
[chat-cpp]: ../../runtime/mw3-re/src/mech3/chat_panel.cpp
[entries-cpp]: ../../runtime/mw3-re/src/upgrades/mods/entry_archives.cpp
[image-library]: ../../runtime/mw3-re/src/gamez/zimage/zimg_library.cpp
[image-texture]: ../../runtime/mw3-re/src/gamez/zimage/zimg_texture.cpp
[mods-cpp]: ../../runtime/mw3-re/src/mech3/mods.cpp
[mp-cpp]: ../../runtime/mw3-re/src/upgrades/mods/mp_mods.cpp
[vulkan-readme]: ../../tools/vulkan-hud/README.md
[prototype-readme]: ../../tools/hud-prototype/README.md
[main-cpp]: ../../runtime/mw3-re/src/frontend/sdl/mw3_main.cpp
[gpu-tests]: ../../runtime/mw3-re/tests/test_gpu_hud.cpp
[profiles-window]: ../../tools/mw3-remaster-launcher/ModProfilesWindow.cs
[vehicle-cpp]: ../../runtime/mw3-re/src/mech3/veh_basic_object.cpp
[turret-cpp]: ../../runtime/mw3-re/src/mech3/turret.cpp
[target-cpp]: ../../runtime/mw3-re/src/mech3/zai_target.cpp
[sdl-platform]: ../../runtime/mw3-re/src/frontend/sdl/sdl_platform.cpp
