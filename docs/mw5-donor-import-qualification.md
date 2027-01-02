# MW5 donor decoder qualification

P04 development qualification, 2026-12-31. The desktop feature remains compiled off.
This advances read-only donor discovery/import; it does not qualify fitting, native gameplay,
export, distribution rights or a release.

## Decoder selection

The Studio targets `net8.0-windows`. NuGet package metadata pins the compatible pair
CUE4Parse **1.2.2** and CUE4Parse-Conversion **1.2.1**, both Apache-2.0,
built from upstream commit `920dc1682278d70ee738383b6fbd3a1e9b7523ea`.
The current monthly releases target net10 and are not a drop-in dependency for this project.
ImageSharp is absent from this resolved net8 dependency tree; its current split licensing
does not apply to these selected packages. P03 has no Unreal package reader; its neutral GLB normalizer, bounds and staging remain shared.

Sources: [parser package](https://www.nuget.org/packages/CUE4Parse/1.2.2),
[conversion package](https://www.nuget.org/packages/CUE4Parse-Conversion/1.2.1),
[upstream release](https://github.com/FabianFG/CUE4Parse/releases/tag/v1.2.2).

Exact NuGet pins and SHA-512 package integrity values are recorded in the Studio lockfile.
The development NuGet advisory check included transitive dependencies and reported no known
vulnerable packages on this date. This is a dated advisory observation, not a general safety claim.

| Added dependency | Exact version | Licence |
| --- | --- | --- |
| AssetRipper.TextureDecoder | 2.2.1 | MIT |
| Blake3 | 2.0.0 | BSD-2-Clause |
| BouncyCastle.Cryptography | 2.5.0 | MIT |
| CommunityToolkit.HighPerformance | 8.3.2 | MIT |
| CUE4Parse | 1.2.2 | Apache-2.0 |
| CUE4Parse-Conversion | 1.2.1 | Apache-2.0 |
| Infrablack.UE4Config | 0.7.2.97 | MIT |
| K4os.Compression.LZ4 | 1.3.8 | MIT (upstream licence URL in NuGet metadata) |
| K4os.Compression.LZ4.Streams | 1.3.8 | MIT (upstream licence URL in NuGet metadata) |
| K4os.Hash.xxHash | 1.0.8 | MIT (upstream licence URL in NuGet metadata) |
| LZMA-SDK | 22.1.1 | MIT |
| Newtonsoft.Json | 13.0.3 | MIT |
| OffiUtils | 2.0.1 | MIT |
| Oodle.NET | 2.1.0 | MIT |
| Serilog | 4.2.0 | Apache-2.0 |
| Serilog.Sinks.Console | 6.0.0 | Apache-2.0 |
| SharpGLTF.Core | 1.0.0-alpha0023 | MIT |
| SharpGLTF.Toolkit | 1.0.0-alpha0023 | MIT |
| SkiaSharp | 2.88.9 | MIT |
| SkiaSharp.NativeAssets.macOS | 2.88.9 | MIT |
| SkiaSharp.NativeAssets.Win32 | 2.88.9 | MIT |
| System.IO.Pipelines | 6.0.3 | MIT |
| Zlib-ng.NET | 1.1.1 | MIT |
| ZstdSharp.Port | 0.9.1 | MIT |

The production graph resolves ZstdSharp.Port to the launcher's existing exact 0.9.1
pin, above CUE4Parse's 0.8.4 minimum. The standalone decoder probe used 0.8.4;
the real Flow acceptance below used the production 0.9.1 graph. Restore adds 24
package records without changing any previously resolved package version. The
lockfile also records the existing launcher Zstd dependency edge needed by that
combined graph and the added native runtime assets; these are not a blanket lock rewrite.

The selected packages include these native assets:

| Package | Included native payload | Studio handling |
| --- | --- | --- |
| CUE4Parse 1.2.2 | `CUE4Parse-Natives.dll` | Excluded from compile/runtime assets; reference only its managed assembly. BC6H/BC7 use the managed AssetRipper decoder directly. |
| Blake3 2.0.0 | Windows x86/x64/arm64 DLLs; Linux arm/arm64/x64 SOs; macOS x64/arm64 dylibs | NuGet supplies RID assets; the Windows x64 build contains `blake3_dotnet.dll`. |
| SkiaSharp.NativeAssets.Win32 2.88.9 | Windows x86/x64/arm64 `libSkiaSharp.dll` | The Windows x64 asset is present. Copy the package's complete licence and native third-party notices to build/publish output. |
| SkiaSharp.NativeAssets.macOS 2.88.9 | macOS `libSkiaSharp.dylib` | Transitive package; not the qualified Windows execution route. |

Other added packages have no native payload in their restored package inventory.
The managed Oodle.NET/Zlib-ng.NET wrappers do not provide a licensed Oodle decoder.
The provider refuses Oodle and Zlib members before extraction, never initializes or
calls the helper download routes, and permits only None/Gzip/LZ4/Zstd. No helper
binary is fetched at runtime. Encrypted indices or selected entries are refused;
there is no key discovery or submission path. Unsupported receipts, pak layouts,
virtual textures, array/volume textures and unsupported pixel formats fail explicitly.


## Installed build evidence

The inspected owner-supplied build receipt `MechWarrior-Win64-Shipping.target` reports
Unreal **4.26.2**, branch `++UE4+Release-4.26`, compatible changelist `14830424`.
This establishes the decoder configuration independently of the historical Raven prototype.
The pak footer reports version **11**, an unencrypted index, and a container length of
**106,548,149,384 bytes**. The index mounted **286,010 entries**. The archive was not copied
or hashed in full. No key lookup, game process or Blueprint execution is part of import.

## Qualification status

The real acceptance uses the actual DonorImportWindow controls without showing a window:
MW5 mode, Browse (the OS picker returns the supplied folder), variant search, selection,
cockpit choice and Confirm produce the options passed to DonorImportFlow.ImportAsync.
That runs the guarded extractor, the same Python bridge/normalizer as file import,
transactional attachment, preview geometry/report loading and saved-project reload.
It does not establish an attended rendered viewport or the visible OS folder dialog.

| Installed selection | Result | Exterior triangles | Joints | Sockets | Cockpit |
| --- | --- | ---: | ---: | ---: | --- |
| Bushwacker BSW-X1 | Headless UI selection, Flow import and reload passed | 34,438 | 136 | 65 | Included; 36,847 triangles |
| Champion CHP-1N | Headless UI selection, Flow import and reload passed | 38,425 | 137 | 62 | Included; 42,365 triangles |
| Nova NVA-PRIME (Clan Black Hawk) | Found and selected with cockpit; extraction passed, Python GLB normalization refused | Not saved | Not saved | Not saved | Per-LOD allocation budget exceeded at accessor 30 |

The index-derived catalog contains **577 variants**, including six Nova variants under
the game's `CLANS/Nova` category. Discovery and primary-asset lookup now preserve
category directories rather than assuming every chassis directly follows `Mechs`.
The previous 486-variant count missed grouped chassis; the earlier claim that
Black Hawk was absent was incorrect. No name-alias table is used: select `Nova`.

The original NVA-PRIME cockpit attempt refused at 504,105,379 retained plus 50,331,648
temporary bytes, above the extractor's chosen 512 MiB allocation cap. The follow-up
raises only that retained-plus-temporary cap to **1 GiB (1,073,741,824 bytes)** so a
normal shipped mech can pass extraction. The provider's aggregate read cap remains
512 MiB: Nova did not hit it. Saved-GLB, Python per-LOD and decoded-image limits also
remain unchanged. Exterior and cockpit have separate owned scene lifetimes, and only a small
copy of the material parameters is kept between a scene and the inventory write, so no scene
geometry stays rooted while the other scene runs; material decoding precedes reservation of
the next section's geometry; completed scene caches are released.

The repeated NVA-PRIME with cockpit passed extraction, then refused in the Python
normalizer with `glb: accessor 30: allocation budget exceeded`. This is the separate
512 MiB per-LOD work-reservation limit in `mech_model_converter/data.py`. Qualification
stopped at this different limit; it was not raised. No donor was attached. The captured
attempt took **48.30 seconds**, with **1,371,353,088 bytes peak working set** and
**1,356,120,064 bytes peak committed memory** for the qualification process, measured
from Windows process high-water counters. These include process/decoder overhead,
not just the extractor's accounted allocations, and exclude Python bridge children.
An earlier attempt lost its diagnostic output in the local measurement wrapper;
its 42.75-second duration and 1,375,309,824-byte peak working set are retained locally
but do not establish a separate result. Nova's saved triangles, joints, sockets,
winding, forward axis and cockpit placement remain **unverified**. Bushwacker and
Champion were not repeated: only admission changed, and their previously successful
allocations and resulting geometry are unaffected.

The reader holds source archives
read-only, verifies index digests and selected member hashes, and checks source
extent/timestamps during operations. This is not a whole-install content comparison.
All real inputs and derived outputs remain local and are absent from fixtures/source.
There is no persistent catalog/thumbnail cache: each mount recomputes its identity;
selection against a changed build is refused. Thumbnail bytes are decoded locally.

Earlier full authored qualification: 107 Python tests ran: 101 passed with six existing isolated-Pillow skips;
74 ModStudioChecks groups passed, including the registered Mw5DonorChecks and
discovery checks, with five Windows file-symlink fixtures unavailable for missing privilege
(four `SKIP` lines and one `NOTE`).
The Studio and checks build completed with zero warnings/errors. The Python group
includes the three P03 donor files, both studio_bridge files and release tools;
packaged MW5 import runs from an isolated authored bundle. No original game assets
are used in those tests. Full native/CMake checks and live gameplay were not run.

The allocation-budget follow-up rebuilt Studio and ModStudioChecks with zero
warnings/errors, passed all 74 ModStudioChecks groups (the same four file-symlink
skips and one unavailable-fixture note), and passed all 61 tests in the four donor
Python files with zero skips/failures/errors. New boundary cases fail against the
old 512 MiB extraction cap at Nova's measured request, accept exactly 1 GiB, and
still refuse above it, negative values and overflow-sized inputs.

The standalone Bushwacker body probe decoded 29,516 triangles, 104 rig joints and
one material slot. This is decoder evidence only: it bypassed the shipping guarded
provider and does not establish UI assembly or cockpit acceptance.

The inspected cooked package summaries report saved-by version `0.0.0`; they do not
independently identify an engine minor. The installed target receipt supplies the
4.26.2 evidence. Missing or unsupported receipts must refuse decoding.

The inspected skin uses raw paint/wear/metal/emissive masks and normals. These maps
must retain their source material ownership; masks are not relabelled as finished
albedo. Final shader/paint baking is outside P04 and must be reported as an omission.

The report also identifies missing material assignments (neutral colour fallback),
extra UV channels, vertex colours/tangents, lower LODs, damage replacements, animation,
audio, gameplay effects and unbound sockets from shared skeletons. Selected required
hardpoints and muzzles still fail if unresolved. Source-game loadout metadata selects
visible weapon meshes only; it does not change MW3 gameplay. Both accepted selections
remain pending donor projects; fitting, native animation and complete exports are later work.

The saved-GLB 512 MiB, Python per-LOD 512 MiB and decoded-image limits remain unchanged;
only the extraction allocation budget is now 1 GiB. Identical PNG payloads
share storage without merging material/role bindings. P03's normalizer validates and
reuses already canonical float32 skin buffers when normalization would write identical
bytes, avoiding a second embedded-texture copy/reader; noncanonical weights still normalize.

Winding qualification compares each geometric face normal against its vertex normals
in both saved GLBs, rather than relying on triangle counts or shading. Keeping source
Unreal face order through the reflected basis gives these results:

| Selection / scene | Agreeing | Opposed | Degenerate or tangent |
| --- | ---: | ---: | ---: |
| Bushwacker exterior | 34,438 | 0 | 0 |
| Bushwacker cockpit | 36,846 | 1 | 0 |
| Champion exterior | 38,425 | 0 | 0 |
| Champion cockpit | 42,365 | 0 | 0 |

Champion's original exterior had zero agreeing and 38,425 opposed faces. The one
Bushwacker cockpit outlier is the same source face before and after the global winding
correction (mesh 4, primitive 0, face 102); its dot-product cosine changes from about
+0.2065 to -0.2065. It remains a reported source geometry/normal disagreement rather
than an arbitrary per-face index repair. Attended inspection of that face is unverified.
Authored skeletal and static assembly tests check the sign and mirrored attachments.
All 65 Bushwacker and 62 Champion explicitly marked exterior sockets/hardpoints survive
the saved socket list, including 20 and 17 weapon markers respectively. Missing shared
skeleton sockets remain explicit omissions; required selected anchors still refuse.

The axis conversion maps Unreal centimetres `(x,y,z)` to neutral metres `(x,z,y)`.
Because this changes handedness, quaternion vector components use `(-x,-z,-y,w)`.
The authored regression compares transformed points against the pinned library's
actual `FQuat.RotateVector` across axis and general rotations; it detected the old
opposite-side quarter-turn. Bone translation, rotation and scale now come from the
original reference pose, with converted/source bone ordering checked. The pinned
[MeshConverter source](https://github.com/FabianFG/CUE4Parse/blob/920dc1682278d70ee738383b6fbd3a1e9b7523ea/CUE4Parse-Conversion/Meshes/MeshConverter.cs)
copies the original quaternion unchanged but omits scale from its converted bone record.
Invalid source normals, rotations and singular scales refuse instead of becoming
invented defaults. Attended orientation/articulation inspection is still pending.

## Review qualification limits

Exterior forward direction is established from geometry weighted to corresponding
front/rear armour joints, rather than their often coincident pivots or an assumed
glTF facing direction. Bushwacker and Champion front geometry lies toward neutral
**+X**, with **+Y up**. The adapter preserves that explicit basis in both the import
and skeleton metadata, recomputing the skeleton descriptor after the update.
An ambiguous direction or missing paired geometry produces `forward: unverified`
and a `forward_axis_unverified` omission; fitting must establish the direction.
The generic P03 file-import defaults are unchanged. The import/skeleton schemas
accept the evidenced +X/+Y pair and the explicit unverified/+Y state; native MW3
controller and fit-output basis contracts remain unchanged.

Cockpit assets have their own component/camera frames. For example, the inspected
Bushwacker camera declares yaw -90 in Unreal, pointing toward neutral -Z. It does
not establish the exterior facing direction. Declared main-component TRS, component
parents, cooked SCS parent links and bone/socket attachment transforms are resolved;
unresolved child transforms are omitted with a report rather than rooted silently.

Microsoft Store/GDK receipt support is **unverified**. The registry discovery path
is covered with authored value-name/`Path` records, including extended DOS paths
and protected-folder refusal. Only the Win64 Shipping target receipt listed above
is qualified for decoding; no actual GDK installation or alternate receipt layout
was available. Discovery of a store registration does not establish import support.

Cockpit availability in the catalog is an **unverified path heuristic** for other
content: it looks for a chassis-local cockpit skeletal mesh, rather than loading
every variant's model reference. Shared or unusually located cockpits may therefore
be unavailable in the picker. Selected imports resolve the actual model reference;
successful selected cases do not establish complete catalog cockpit coverage.

Hostile-package allocation and recursion safety inside the pinned upstream decoder
is **unverified**. Studio bounds archive reads, metadata packages/depth, export
counts (including metadata packages), serialized metadata, decoded textures and
neutral geometry. These checks do not prove that every upstream array allocation
or recursive deserialization is bounded before those checks run. This is local
development qualification on owner-supplied content, not a hostile-file sandbox.

## Default paint source and carried parameters (#1410)

Where an installed MW5 mech's default look actually comes from, established from
the decoded asset graph the extractor reads (metadata exports only; no Blueprint
execution), together with the earlier decoded-asset observation above that the
inspected skin uses raw paint/wear/metal/emissive masks and normals rather than
a finished albedo:

1. The variant's MDA `MechData.DefaultMech` names the loadout primary asset
   (`<Chassis>_Loadout`, resolved in the chassis namespace like the other
   primary assets). The loadout's
   `MechLoadout.SkinCustomization.MechSkinAssetId` names the skin package — the
   game's `.../Skins/<Chassis>_Default_SKN` for the default look.
2. That package's `UnitSkin` export carries `MechMaterialInstances[]`, each with
   `MaterialSlotName`, a `MaterialInstance` reference, and `InstanceSkinParameters`
   holding `TextureParameters`, `VectorParameters`, `ScalarParameters` and
   `SwitchParameters` arrays (entries are `ParameterName` + `Value`; vector values
   are R/G/B/A objects, scalar values numbers, switch values booleans).
3. Mesh sections resolve their native material from the skeletal/static mesh
   material slots, and the skin's per-slot `MaterialInstance` replaces it, exactly
   as the skin's texture overrides already did. Weapon meshes come from the
   hardpoint asset's `HardpointVisuals` CDO `SkeletalMesh`, and their own slot
   names (Variant, Weapons, MissileHead, ...) are covered by the same skin entries.
   Before #1410 the weapon path passed `skinOverrides: null`, so those slots
   reported "No source material assigned" and fell back to the flat 0.65 grey
   base colour; the extractor now passes the skin overrides through for weapons
   as well. Missing or ambiguous consumed colour inputs can still retain the
   plain fallback, with the reason recorded in the material's outcome.
4. A material instance's own parameters live in `TextureParameterValues`,
   `VectorParameterValues`, `ScalarParameterValues` and `SwitchParameterValues`
   on the instance and its `Parent` chain. The extractor walks that chain
   parent-first (child values win, cycles refuse) and carries all four arrays.
   No instance read so far had a `SwitchParameterValues` entry, and the bake uses
   no switches. Unreal may keep them elsewhere, so a missing switch proves nothing.

What the extractor emits, bounded and closed:

- The optional inventory object is
  `{"exterior": {material: {"vector": [...], "scalar": [...], "switch": [...]}},
  "cockpit": {...}` under `material_parameters`, using the GLB's stable material
  names. Each scene allows 256 materials and each material 128 carried
  vector/scalar/switch parameters. Values must be finite with magnitude at most
  1e6; switches are 0/1.
- C# and Python trim the .NET `Char.IsWhiteSpace` set, then require 1 through
  128 UTF-16 code units and no Unicode control characters. U+001C through U+001F
  are not trimmed and are refused. Spaces and brackets inside real names pass.
  The extractor applies this rule to texture names too.
- An unset source entry does not claim a name. Within a source list, two global
  entries with usable values and the same name refuse. Material-instance
  `ParameterInfo.Association` may be absent, numeric 0, `GlobalParameter`, or
  `EMaterialParameterAssociation::GlobalParameter` for a global entry. Other
  associations are left out, with name, association, index and package retained
  in `extras.omittedParameters` for the material's import report. No material
  layer or blend evaluation is attempted.
- Parent-first collection retains child overrides across separate lists. Skin
  overrides win afterwards. Only new carried names count against the 128 limit.
  The closed Python inventory has no placeholders or associations; duplicate
  and case-colliding names there refuse.
- The GLB extras contain `textureParameters`, `vectorParameters`,
  `scalarParameters` and `switchParameters`. The scene-writing methods return
  small parameter JSON copies, not the scenes; decoded-image and geometry
  reservations are released between exterior and cockpit.
- Inventory validation precedes staging. Unknown GLB material names and
  disagreements between the inventory and GLB extras are checked during the
  staged bake. A refusal removes staging and publishes nothing.
- The extractor binds a unique finished source colour map. With several
  candidates it prefers exact `BaseColor`, independently of list order;
  otherwise it binds none and carries the competing names in the material's
  report notes. It never chooses a finished map merely because it was first.

The Python bake selects the path before resolving inputs. An existing
`baseColorTexture` stays untouched. Otherwise the established order is paint
mask, finished colour map, MetalID-only bake, then one `Black Metal Color`.
Glass is not image-baked: it keeps an existing albedo, or applies a unique
outside tint to `baseColorFactor` and names it. A plain weapon colour is also
applied to `baseColorFactor` and reported.

| Map | Channel | Approximate meaning |
| --- | --- | --- |
| `RGBPaintMask` | red | paint amount, including lighter and darker camouflage |
| | red only / red + green / red + blue | primary / secondary / tertiary paint |
| | black | bare metal |
| `MetalID` | red, green, blue | kinds of metal, including under paint |
| `(R)Scratch(R)(G)Dirt(G)(B)Grime(B)` | red, green, blue | worn edges, dirt, grime |

Unique matches win. With several matches, the exact names `RGBPaintMask`,
`MetalID`, `(R)Scratch(R)(G)Dirt(G)(B)Grime(B)` and `ColorAlphaMetallic` resolve
their respective map roles. Colours prefer `PaintColorPrimary`,
`PaintColorSecondary`, `PaintColorTertiary`, `MetalColorMultiplier`, `DirtColor`
and `GrimeColor`. Thus `MetalColorMultiplier` wins over `Black Metal Color`,
and `GrimeColor` wins over `Grime Colour`.

Only inputs consumed by the selected path are resolved. Finished maps ignore
metal/wear inputs; painted materials ignore alternative finished maps.
Only contributing paint channels require their colours. Dirt/grime colours and
strengths are not consulted without a wear map. `ColorGrunge` is wear, not a
finished colour map. A used ambiguous input retains the plain fallback, naming
every competitor. Missing required paint colours or a metal colour with a
MetalID map retain the fallback. Without MetalID, exposed metal with no metal
colour keeps the existing neutral `[1.0, 1.0, 1.0]` multiplier and explicitly
reports that assumption. This choice preserves the previous pixel calculation.

For active wear channels, missing `DirtColor` or `GrimeColor` disables that
layer; missing strength for a resolved layer assumes 1.0. Both are reported.
Zero channels and zero-strength layers do not resolve unused colours. These are
explicit approximations, not silently recovered donor values. A MetalID-only successful bake is described
as bare metal only; a refused bake never claims that result.

Colour vectors are linear light; the baked PNG is sRGB. A finished colour map
such as `ColorAlphaMetallic` preserves its sRGB values without shader evaluation,
subject to RGB conversion, whole-step reduction to at most 2048 pixels on the
longest side, and PNG re-encoding. The existing bake formula, metal brightness,
encoder and dimensions are unchanged. No lighting, emissive or environment
term is evaluated. Raw maps remain available; only the bound surface normal
retains role `normal`, and additional normals become `other`.

Each material and scene has one outcome entry, including its missing inputs,
assumptions, ignored supplied names and normal demotions. Long text alone
creates continuation entries of at most 1024 characters; competing names are
not truncated. Keys are safe, unique and at most 128 characters, and context
is the exact `scene.material`, not the display slot. Supplied inputs such as
`MetalColorTexture`, `PaintColorMultiplier`, `Anodized Color` and `Emissive Color`
are named as left out when unused. Extractor fallback entries also carry
`scene.material`; a successful replacement removes only that owned fallback.
A retained fallback entry is updated in place with the final refusal.

Maps of one material may differ in size: the Nova's `Variant` has a 128 pixel
paint mask beside a 4096 pixel `MetalID`. Smaller maps are stretched to the
largest one after reduction, and the report gives the sizes. Maps of one size are
not touched. A map whose picture data is damaged costs only its own material the
bake: that one keeps its plain fallback, and the report names the map.

A baked picture of 2048 by 2048 takes 16 MiB when the fit and the converter decode
it, and they allow 128 MiB for all pictures. A mech with more than eight such
materials is refused there. The mechs checked so far have at most three.

Image and texture slots and minimum report capacity are checked before decoding;
the complete channel-dependent report is checked after decoding and before
the shader approximation, PNG encoding and publication.
One helper owns a material's temporary arrays. The shared source-pixel decode
budget is 1536 Mi pixels for exterior and cockpit together, charged before
conversion. Thirty materials with three 4096 by 4096 maps use 1440 Mi pixels and
fit. Each source image is reduced and released before the next is decoded.
This bounds cumulative decode work, not just the smaller output dimensions.
The GLB preflight serializes the prospective document including the new image,
view, texture, binding, extras and buffer length, and counts both padded chunks
before extending the BIN or writing the baked PNG. The final rewrite also
checks the 512 MiB GLB limit.

These remain approximations of the donor shader. Metal brightness and exact
wear curves are not recovered evaluations. Local saved qualification inputs
exist for Bushwacker, Champion and Nova. A local
comparison of the three saved Bushwacker albedo PNGs found them byte-identical,
and the Nova and the Champion also bake. Those inputs are game data, so no test in
the repository has them. None of this establishes visual agreement with MW5.
