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
| Bushwacker BSW-X1 | Headless UI selection, Flow import and reload passed | 34,438 | 136 | 6 | Included; separately validated |
| Champion CHP-1N | Headless UI selection, Flow import and reload passed | 38,425 | 137 | 6 | Included; separately validated |
| Black Hawk | No catalog chassis named `BlackHawk`; no selected extraction | Unverified | Unverified | Unverified | Unverified |

The index-derived catalog contains 486 variants. The reader holds source archives
read-only, verifies index digests and selected member hashes, and checks source
extent/timestamps during operations. This is not a whole-install content comparison.
All real inputs and derived outputs remain local and are absent from fixtures/source.
There is no persistent catalog/thumbnail cache: each mount recomputes its identity;
selection against a changed build is refused. Thumbnail bytes are decoded locally.

Authored checks: 104 Python tests ran: 98 passed with six existing isolated-Pillow skips;
74 ModStudioChecks groups passed, including the registered Mw5DonorChecks and
discovery checks, with five Windows file-symlink fixtures unavailable for missing privilege
(four `SKIP` lines and one `NOTE`).
The Studio and checks build completed with zero warnings/errors. The Python group
includes the three P03 donor files, both studio_bridge files and release tools;
packaged MW5 import runs from an isolated authored bundle. No original game assets
are used in those tests. Full native/CMake checks and live gameplay were not run.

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

The existing 512 MiB and decoded-image limits remain unchanged. Identical PNG payloads
share storage without merging material/role bindings. P03's normalizer validates and
reuses already canonical float32 skin buffers when normalization would write identical
bytes, avoiding a second embedded-texture copy/reader; noncanonical weights still normalize.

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
