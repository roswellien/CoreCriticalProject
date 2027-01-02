# Launcher and website release checklist

This checklist is the maintainer's ordered release path. It uses the committed
launcher builders and update-catalog tool; interactive review, installed tests,
Cloudflare uploads and feed promotion are written steps. Only the maintainer's
account publishes. Keep credentials, local dependency outputs, MW3-RE runtime
inputs and release artifacts outside Git.

## Launcher release

For an MW3-RE runtime-only update with no new launcher or installer:

- Skip the launcher dependency, publish and installer steps (3 and 4) and
  installer publication in step 7.
- In step 5, test the signed runtime update and rollback on an existing
  supported install instead of a new installer.
- In step 6, reuse the approved signed launcher `.ccupdate` and matching ZIP;
  `build_catalog.py` still requires both packages.
- In step 7, upload only the new runtime objects; confirm the reused launcher
  objects already exist with the same size and SHA-256. Add only the new
  runtime paths to the Worker's route list and retain all existing entries.
- Verify the protected Setup listing (step 10) only if it changed.

1. **Start from reviewed source.** Merge the release PR from `develop` to
   `main`, then make a fresh clone of the repository and check out that exact
   merged `main` SHA. Confirm the clone is clean and record the SHA. Read the
   launcher version from `tools/mw3-remaster-launcher/MW3RemasterLauncher.csproj`;
   do not edit release source after this point. Use a new public version and
   positive update sequence for a new release.

2. **Supply the build inputs.** Use Windows with the .NET SDK required by the
   launcher project, Inno Setup 7 (`ISCC.exe`), and the Windows SDK SignTool.
   Stage the MW3-RE runtime directory with
   `tools/remaster-launcher/stage_mw3_re_runtime.py` (its --help lists inputs);
   include its `runtime.json` receipt. The clone needs `git submodule update --init`
   first (the setup kit in `runtime/mw3-re/extern/re-kit`), and `--freetype`
   names a FreeType 2.14.3 install prefix, such as the `deps\ttf` folder that
   `runtime/mw3-re/tools/windows/build_deps_ttf.cmd` builds; `mw3.exe` links it
   statically through RmlUi, and the script ships its notices. `--fidelityfx-sdk` names the
   `Kits/FidelityFX` folder of AMD's FidelityFX SDK 2.4.0, which gives players FSR. The runtime is
   generated output and stays local. The release builder validates it before packaging. The maintainer also
   supplies, outside the clone, the update signing PEM and key ID, plus Azure
   Artifact Signing's SignTool Dlib and metadata file and its locally authenticated
   signing credentials. Never commit any private key, signing metadata with
   credentials, or token.

   If the MW3-RE runtime changes and existing players need an update, package
   it with the committed `tools/native-preparation/build_precompiled_update.py`,
   using the same runtime directory, reviewed `InstallPrecompiledRuntime.exe`,
   original-file input directory (read-only), and a fresh output directory:

   ```powershell
   python tools/native-preparation/build_precompiled_update.py `
     --runtime '<validated local precompiled runtime directory>' `
     --preparer '<reviewed InstallPrecompiledRuntime.exe>' `
     --game '<user-supplied original game directory>' `
     --output '<fresh runtime update output>' --version '<public-version>' `
     --sequence <positive-runtime-sequence> `
     --signing-key '<external update-signing PEM>' --key-id '<trusted-key-id>'
   ```

   For MW3-RE schema-2 runtimes, also pass `--minimum-launcher-version 1.0.73`
   (or newer) and `--stage-plan-tool <path-to-LauncherChecks.exe>`, and reserve
   a distinct public numeric `<public-version>` that does not collide with any
   published legacy `/mw3/<version>/` object. Keep its output names
   `<version>.mw3update` and `<version>.zip`. Do not include the original game
   directory in the output.

3. **Stage the pinned launcher dependencies.** Run
   `tools/mw3-remaster-launcher/fetch_controller_runtime.ps1`; it downloads and
   hash-checks SDL 3.4.18 into ignored `local/`. Build Unshield from the pinned
   source recipe and stage its reviewed output:

   ```powershell
   pwsh -NoProfile -File tools/mw3-remaster-launcher/fetch_controller_runtime.ps1
   $mediaBuild = Join-Path $env:TEMP 'mw34-installer-media-release'
   pwsh -NoProfile -File tools/mw3-remaster-launcher/build_media_tools.ps1 `
     -OutputDirectory $mediaBuild
   pwsh -NoProfile -File tools/mw3-remaster-launcher/stage_media_tools.ps1 `
     -PublishDirectory local/launcher-release/Publish `
     -MediaBuildDirectory (Join-Path $mediaBuild 'payload')
   ```

   Use fresh ignored output directories. The media-tools build requires an
   installed CMake and Visual Studio C++ toolchain; it downloads only the
   source archives whose hashes are pinned in the committed script.

4. **Publish and package.** Publish the launcher into the same fresh
   `Publish` directory (so staged dependencies are not overwritten):

   ```powershell
   dotnet publish tools/mw3-remaster-launcher/MW3RemasterLauncher.csproj `
     -c Release -r win-x64 --self-contained true `
     -o local/launcher-release/Publish `
     --artifacts-path local/launcher-release/dotnet-artifacts
   ```

   Then run the committed orchestrator with the maintainer-supplied inputs:

   ```powershell
   pwsh -NoProfile -File tools/mw3-remaster-launcher/build_launcher_release.ps1 `
     -Compiler '<path to ISCC.exe>' `
     -PublishDirectory 'local/launcher-release/Publish' `
     -NativePreviewDirectory '<validated local precompiled runtime directory>' `
     -OutputDirectory 'local/launcher-release/Release' `
     -Version '<public-version-preview>' -Sequence <positive-sequence> `
     -SigningKey '<external update-signing PEM>' -KeyId '<trusted-key-id>' `
     -WindowsSignTool '<path to signtool.exe>' `
     -SigningDlib '<external Azure signing Dlib>' `
     -SigningMetadata '<external Azure signing metadata>'
   ```

   The orchestrator pre-signs `NativePreview` once with
   `sign_native_preview.ps1` (which signs unsigned PE binaries via
   `sign_windows.ps1`, keeps `metadata/build-observation.json` immutable as the
   pre-signing build witness, updates `runtime.json` pins and
   `provenance.build_id`, and verifies the runtime contract before packaging),
   then calls `build_installer.ps1`, `build_ccupdate.ps1`, `sign_windows.ps1`
   and `sign_runtime_update.ps1`. External release scripts that invoke
   `build_installer.ps1` separately for paired `UpgradeSetup` and `Setup`
   installers should pre-sign `NativePreview` once with `sign_native_preview.ps1`
   first so both installers ship byte-identical signed runtime binaries. Review
   `Release/launcher-release.json`, `native-preview-signatures.json` and each
   installer receipt. Publish the exact
   `setup_filename` from `installer-build.json`. The installer must keep its
   version in its filename, and the update files must be named
   `<version>.ccupdate` with the matching `<version>.zip`.

   For offline launcher updates, create the optional wrapper
   `<version>-cc-update.zip` containing the two files at the archive root named
   exactly `<version>.ccupdate` and `<version>.zip`, plus a `README.txt` with
   import instructions. Test the ZIP before publication. Write a `README.txt`
   and `SHA256SUMS.txt` for each installer/update download directory using the
   exact receipt filenames and SHA-256 values; do not rename the built installer
   or either update file.

   Optional Mod Studio bundling sits behind `-IncludeModStudio` on
   `build_installer.ps1` (off by default until part 1 finishes in PR 3, so
   standard launcher releases remain unchanged). When enabled,
   `build_installer.ps1` publishes
   `tools/core-critical-mod-studio/CoreCriticalModStudio.csproj` self-contained
   (`win-x64`) into `ModStudio\` (verifying every launcher publish file's
   SHA-256 before and after so no launcher file changes) and adds a Start-menu
   shortcut to `ModStudio\Core Critical Mod Studio.exe`. When
   `Tools\PlannerPython\` is staged, it also copies the file list from
   `tools/release/mod-tools-files.json` into `Tools\ModTools\`, verifies every
   pinned wheel in `tools/release/mod-tools-requirements.txt` — Pillow `12.3.0`
   and NumPy `2.3.5`, each only as its `cp314` `win_amd64` wheel — against its
   pinned SHA-256 (downloading from PyPI or taking a local `-PillowWheel` /
   `-NumPyWheel` path), refuses any member that collides with another wheel or
   the shipped Mod Tools files, requires each wheel's own LICENSE files in
   its `dist-info` directory, and extracts all wheels into
   `Tools\ModTools\site-packages\`, writes `Tools\ModTools\tools-version.json`
   with per-file SHA-256 hashes plus the per-wheel version and wheel digest
   fields, and runs
   `Tools\PlannerPython\python.exe -I -B Tools\ModTools\games\mw3\mod-tools\studio_bridge.py version`
   to require Pillow `12.3.0` and NumPy `2.3.5`, followed by a synthetic
   array/image smoke test against the installed bundle alone. Every wheel
   member is listed in the generated Inno include, so the uninstaller removes
   exactly that accounted inventory. `Tools\ModTools\site-packages\` is excluded from
   re-signing. Unlike the Python embeddable package, Pillow's and NumPy's
   upstream `.pyd`/`.dll` files are not Authenticode-signed, so a signed build
   with `-IncludeModStudio` currently fails the all-binaries-signed check;
   #824 PR 3 must settle that before it turns the switch on.

5. **Review and test before upload.** Verify the source SHA and artifact hashes
   in the receipts; verify every Windows signature and timestamp across the
   staged publication (including `NativePreview\`, `Tools\PlannerPython\` and
   `Tools\Unshield\`, which `build_installer.ps1` enforces before invoking
   `ISCC.exe`, plus `ModStudio\` when `-IncludeModStudio` is enabled); inspect the installer contents and confirm the original game
   media and signing material are absent. On an isolated Windows test account
   or VM, install the signed setup with user-supplied original game files,
   upgrade an existing supported install using the signed `.ccupdate` and
   matching ZIP, confirm settings, saves, packs and the precompiled runtime are
   preserved as expected, then test runtime update/rollback when the release
   changes the runtime. Record results and clean up only the isolated test
   installation. Do not publish until these checks pass.

6. **Prepare the signed online catalog.** Use the committed
   `tools/update-service/build_catalog.py` with the new (or, for a runtime-only
   release, the approved reused) launcher metadata and
   the current approved signed runtime metadata/package (or the new runtime
   package when it changes). It requires version-matched `.ccupdate`/`.mw3update`
   files and companion ZIPs, the installed `update-trust.json`, the external
   update signing key, key ID, approved origin and a new catalog sequence.
   For a launcher release, `--launcher` is the fresh `.ccupdate`; for a
   runtime-only release, it is the approved signed launcher `.ccupdate` (with
   its companion ZIP beside it) and `--runtime` is the new `.mw3update`:

   ```powershell
   python tools/update-service/build_catalog.py `
     --launcher '<new-or-approved-launcher-output>/<version>.ccupdate' `
     --runtime '<approved-runtime-output>/<runtime-version>.mw3update' `
     --base-url 'https://core-critical-updates.jcblackwell84.workers.dev' `
     --sequence <new-catalog-sequence> --output '<fresh-catalog-output>' `
     --signing-key '<external update-signing PEM>' --key-id '<trusted-key-id>' `
     --trust-file tools/mw3-remaster-launcher/update-trust.json
   ```

   This verifies both signed packages (binding catalog metadata to the exact
   verified bytes and companion ZIPs, rejecting input drift) and writes a signed
   catalog plus `publication.json`; it does not upload. When `--runtime` uses
   `mw3-local-runtime-v1`, `publication.json` targets the legacy playtest route
   `/channels/playtest/catalog.json` (`online-updates/catalogs/playtest/`). When
   `--runtime` uses `mw3-re-runtime-v1`, it requires a paired launcher version
   `>= 1.0.73` meeting `minimum_launcher_version` and targets the separate
   MW3-RE route `/channels/playtest/mw3-re/catalog.json`
   (`online-updates/catalogs/playtest/mw3-re/`). Both routes keep
   `channel: "playtest"` and must use globally increasing catalog sequences
   across transitions. If only the launcher changed, retain the existing runtime
   version and signed package. Catalogs expire after 30 days, so a renewal still
   needs a new higher catalog sequence.

7. **Upload immutable release objects to R2.** The R2 bucket is
   `core-critical-playtests`. The public read-only Worker is
   `core-critical-updates`, with R2 binding `UPDATES`; its public base URL is
   `https://core-critical-updates.jcblackwell84.workers.dev`. Use the
   maintainer's authenticated Wrangler session. For each entry in the
   `objects` array in `publication.json`, upload its exact local file to the
   listed key unless that immutable key already exists with the same size and
   SHA-256 (as for a reused, unchanged package). Never upload to an existing
   key whose size or SHA-256 differs. The catalog builder names update objects under
   `online-updates/launcher/<version>/` and
   `online-updates/mw3/<version>/`. Never overwrite a versioned key with
   different bytes.

   The signed installer is a separate, protected Setup download. Upload it
   under `installers/<release-date>-<revision>/<setup_filename>` in that same
   bucket, with the `README.txt` and `SHA256SUMS.txt` for the exact artifact.
   During pre-promotion staging, preserve the current private Setup rows; add
   the new installer/update links and checksums to both current catalog
   snapshots at `packs/2026-10-21-r1/` and `packs/2026-10-21-r2/`. Retain immutable
   artifacts required for current and valid signed updates; the post-promotion
   retention gate removes superseded default listings and retires eligible
   objects. The public update-only Worker must
   not expose installer, pack, ISO, patch or other protected objects.

   Wrangler command form for each object (use a new local readback file):

   ```powershell
   npx --yes wrangler@4.151.0 r2 object put 'core-critical-playtests/<object-key>' `
     --file '<local-file>' --remote --content-type '<content-type>'
   npx --yes wrangler@4.151.0 r2 object get 'core-critical-playtests/<object-key>' `
     --file '<fresh-readback-file>' --remote
   ```

   Compare readback byte count and SHA-256 to the local receipt.

   Then extend the existing Worker's allowlist with the new update
   metadata/package paths and exact byte counts from `publication.json`,
   retaining every existing entry. The allowlist is spread over the text
   bindings `PUBLIC_OBJECTS`, `PUBLIC_OBJECTS_EXTRA`, `PUBLIC_OBJECTS_EXTRA_2`
   and so on, because Cloudflare limits each one to 5,120 bytes. In the
   Cloudflare dashboard, open Workers & Pages → `core-critical-updates` →
   Settings → Variables and Secrets. Copy the JSON object from the
   highest-numbered of those bindings and add one entry for each new object
   listed in `publication.json` using `public_path` as the property name and
   `key` and `bytes` as the value. If the result is over 5,120 bytes, leave
   that binding unchanged and put the new entries in a new binding with the
   next number instead (see
   [Route list bindings](../tools/update-service/README.md#route-list-bindings)).
   Before creating the first numbered binding, deploy the tracked Worker source
   and confirm that an existing update route still downloads; an older Worker
   ignores numbered bindings and would answer 404 for their routes. Then save
   and deploy. Keep the `UPDATES` R2 binding connected to `core-critical-playtests`;
   never replace the allowlist with only the new release or edit an earlier
   binding. The Worker source is tracked at
   `tools/update-service/worker.mjs`. The Worker returns 404 for unlisted
   paths, so only now download each new update object through the Worker and
   verify full SHA-256, byte count and a resumed Range request.

8. **Prepare the GitHub Release draft.** Draft the release for the exact
   version against the recorded source SHA. Check for an existing tag or
   release and verify that any existing tag resolves to that SHA. Confirm
   the Discord release observer is present in the source commit and, before
   promoting the feed, that the Discord sender is activated. Add release
   notes with the target marker. Follow the
   [launcher publication gate](github-workflow.md#launcher-publication-gate)
   for tag, preview and marker rules.

9. **Promote the signed feed.** With the allowlisted objects verified in
   step 7, upload each signed catalog first to its sequence archive key
   (`online-updates/catalogs/playtest/<sequence>.json` for legacy, or
   `online-updates/catalogs/playtest/mw3-re/<sequence>.json` for MW3-RE), then
   to its live feed object (`online-updates/catalogs/playtest/catalog.json` or
   `online-updates/catalogs/playtest/mw3-re/catalog.json`). Keep the existing
   playtest announcement feed on the legacy `/channels/playtest/catalog.json`
   route so older launchers can still self-update. For the initial MW3-RE feed
   rollout, deploy the updated Worker allowlist and publish/verify the live
   MW3-RE catalog **before** shipping a compatible launcher release (`>= 1.0.73`)
   whose `online-updates.json` adds `mw3_re_catalog_url`. Confirm the prior live
   catalog has not changed since review before promotion. Read back the live
   object, verify its hash and signature, then check discovery and download
   through the public Worker. Retain the prior catalog and publication receipts
   for rollback evidence.

   The exact upload/readback and catalog checks are also documented in
   [`tools/update-service/README.md`](../tools/update-service/README.md).

10. **Verify the protected Setup listing.** Read back both playtest Setup
    catalog snapshots from these R2 keys: for each of `r1` and `r2`,
    `packs/2026-10-21-<revision>/index.html`,
    `packs/2026-10-21-<revision>/packs.json` and
    `packs/2026-10-21-<revision>/SHA256SUMS.txt`. Verify only the intended
    setup rows, release fields and checksum lines changed; preserve unrelated
    rows. After verified signed promotion, reconcile both snapshots to
    latest-only under the retention gate below. Read the objects back after
    upload, then
    check the versioned installer URL and download filename through
    `playtest.corecritical.dev`. Keep this protected installer publication
    separate from the public update-only feed.

11. **Publish the draft and verify the receipts.** After verifying the live
    signed feed, publish the draft. Follow the
    [launcher publication gate](github-workflow.md#launcher-publication-gate)
    to verify the GitHub Release and Discord announcement and record their
    URLs and the signed catalog sequence on the release checklist issue.



## Post-promotion playtest storage retention

Owner policy (#1278): the protected playtest page lists the newest promoted
release per supported product/platform and newest approved pack per pack ID.
R2 keeps only the newest launcher/runtime release per shipping product/platform
and newest asset pack per ID, except artifacts still required by current or
unexpired signed catalogs, rollback/dependency references or listings. Keep
superseded asset packs and launcher/runtime artifacts in separate private
maintainer-configured HEL archives with
their original object keys and independently verified SHA-256 receipts. The
10 GB budget is a target; never break signed downloads to meet it.

All supported publication paths must use the same conditional publication lock
from before the first promotion-related mutation through signed-feed readback,
latest-only listing reconciliation and retention receipt. Preserve each
previous and new signed catalog envelope at its exact immutable sequence key;
verify complete coverage of all envelopes that can still be valid before
enabling retention. The maintainer
driver and configuration contract are described in
[playtest retention](../tools/asset-catalog-service/README.md#playtest-retention).
Use its guarded publish-command wrapper around the complete existing
promotion procedure; it runs reconciliation only after a successful command.
The release command must update the private promotion receipts/configuration
after verified publication. Do not run the retention command on every partial
object upload, skip the final gate, or race a manual writer.

A failure to archive, verify a listing, prove conditional storage semantics or
resolve a signed reference defers deletion (and is recorded on the release
checklist); it does not require taking a valid newly published release offline.
Retry reconciliation with the same lock once the blocker clears. Record the
exact retained/deferred/removed objects, before/after byte usage and the six
listing readbacks alongside the release receipt. Never enable destructive
apply until the maintainer has approved the scoped credentials, verified
conditional operation probes, and coordinated all writers.

## Asset pack updates

Asset pack archives and their signed catalog are published separately from
launcher and runtime releases, on the `core-critical-asset-catalog` Worker.
The launcher downloads an installed pack's update itself, checks it against the
signed catalog and installs it. Archives are public at
`/packs/<release>/<file>.mw3pack` on that Worker (owner decision 2026-12-05,
issue #852); the catalog is a static asset. Worker source, what is public and
the publish steps are in
[`tools/asset-catalog-service/README.md`](../tools/asset-catalog-service/README.md).
Upload each new archive to a new `packs/<release>/` folder in
`core-critical-playtests`, point the catalog entry's `archive.url` at the
Worker, then re-sign and promote the catalog. Newly issued asset catalogs must expire within seven days of issuance; refresh
an unchanged catalog with a higher sequence before expiration using the existing
approved signing process. Existing signed catalogs retain their original expiry.
Never promote a catalog whose entries need a newer runtime before that runtime
update is live.

## Website deployment

The public project site at `corecritical.dev` uses the existing Cloudflare Pages
project `core-critical`. Its sources, approved illustrations, media metadata and
Pages Function are tracked in `website/`. From the repository root, run
`python website/build.py` and inspect the generated `website/dist/`. The build
reads MechLab news directly from `docs/mechlab/` and uses the existing public
media URLs in `website/data/media-assets.json`; it does not copy or download
original footage. To publish with Wrangler, run from `website/` so it discovers
the Pages Function in that project root:

```powershell
Set-Location website
npx --yes wrangler@4.151.0 pages deploy dist --project-name core-critical
```

The existing project uses this repository's `main` branch, `website/` root,
`python3 build.py` build command and `dist` output. Keep `functions/` beside the
build command, outside `dist/`. Keep the project and the pinned
`a67a6e69.core-critical.pages.dev` media deployment. Confirm the deploy URL and
inspect all pages, MechLab news, media gallery and YouTube carousel. Do not put
Cloudflare tokens in Git. The cross-repository MechLab publishing bridge is
retired; dated notes publish directly with this repository's website build.
See [website/README.md](../website/README.md) and
[website/CLOUDFLARE.md](../website/CLOUDFLARE.md) for local preview and cutover
details.

## Evidence and external inputs

Record the merged `main` SHA; tool versions; runtime and artifact identities;
signature, install, upgrade, update and rollback results; R2 keys and readback
hashes; catalog sequence and public discovery result; Setup listing readback;
and Pages deployment URL. The maintainer supplies the precompiled runtime,
Inno Setup, Windows SDK, Visual Studio/CMake toolchain, Azure signing
credentials, update signing private key, and authenticated Cloudflare access.
These are deliberate external inputs; no local orchestration script or private
path is required from the previous machine.
