# Online update delivery

Core Critical 1.0.38 adds **Updates** (Settings → System in current versions). Existing installations
need one launcher setup or `.ccupdate` upgrade to acquire this feature. Launcher
and MW3 versions remain independent: the initial catalog promotes launcher
1.0.38-preview and precompiled runtime 1.0.37.

The owner authorized public **update-only** downloads on October 25. The Worker
serves an explicit path-to-object allowlist using the existing private R2
binding. It accepts GET/HEAD only and never accepts a bucket key from a caller.
It does not expose packs, ISO/patch files, bucket listing, write operations or
the private download website. The bucket's public development URL stays disabled.
See [Cloudflare's R2 binding API](https://developers.cloudflare.com/r2/api/workers/workers-api-reference/).

The installed `online-updates.json` contains the approved HTTPS origin and
channel. It is separate from the existing strict `update-trust.json`. Catalogs
and individual packages use installed trusted RSA public keys; fetching an
unknown key from the feed is not supported. The catalog signature covers exact
decoded payload bytes. Each entry identifies a product, numeric/public version, release sequence,
minimum launcher, contract, metadata and payload hashes/sizes, and exact
filenames. Delivery supports Windows x64 on the promoted `playtest` channel:

- **Legacy route** (`/channels/playtest/catalog.json`, R2 key
  `online-updates/catalogs/playtest/catalog.json`, archive
  `online-updates/catalogs/playtest/<sequence>.json`): serves `launcher-inno-v1`
  and legacy `mw3-local-runtime-v1`. Keep this route unchanged for older
  launchers and the announcement feed.
- **MW3-RE route** (`/channels/playtest/mw3-re/catalog.json`, R2 key
  `online-updates/catalogs/playtest/mw3-re/catalog.json`, archive
  `online-updates/catalogs/playtest/mw3-re/<sequence>.json`): serves
  `launcher-inno-v1` (>= 1.0.73) paired with `mw3-re-runtime-v1` (requiring
  `minimum_launcher_version >= 1.0.73`). Selected only by eligible marked MW3-RE
  installations when `online-updates.json` supplies an explicit
  `mw3_re_catalog_url` on the same approved origin and exact path. Without
  `mw3_re_catalog_url`, MW3-RE installations keep launcher-only discovery on the
  legacy route and local signed import; a legacy runtime is never offered to
  MW3-RE.

Both catalogs sign `channel: "playtest"` and share one globally increasing
catalog sequence across feed transitions. Reserve distinct public numeric game
versions for MW3-RE runtimes so immutable `/mw3/<version>/` objects never
collide with legacy runtime versions. It does not enroll users in unpromoted
experiments or implement other games.

The client rejects expired/future catalogs, older/conflicting catalog sequences,
unapproved hosts, redirects, unsupported targets/contracts and package/catalog
disagreements. It downloads outside installation locks, shows byte progress,
and caches by application/product/sequence/hash. Strong ETag and validated
Range/If-Range permit resume. A full 200 restarts the transfer; every finished
artifact is completely hashed before use. The bounded retries distinguish
user cancellation, stalled bodies and sign-in/HTML responses.

A saved plan survives launcher replacement. The restarted launcher offers to
continue; it rechecks online promotion, the saved signed catalog and the owned
helper result before installing the runtime. Runtime installation still uses
the original-input checks, complete validation and atomic selection in
`RuntimeUpdates`. Its rollback retains the sequence high-water mark. The
launch/install gate is acquired before product mutation locks; the launcher
holds its launch lease through its coordinator session. It does not terminate
a player's game. Whole-launcher transactional rollback is not implemented.

## Publishing

1. Build/sign the normal launcher and precompiled runtime packages using the
   existing builders. Give each changed product a new version/sequence. Retain
   `<version>.ccupdate`, `<version>.mw3update`, and each matching `<version>.zip`
   in separate product directories. Installer filenames come from the receipt.
2. Run `build_catalog.py --launcher <version>.ccupdate --runtime <version>.mw3update
   --base-url <approved-origin> --sequence <new-catalog-sequence> --output <fresh-dir>
   --signing-key <external-private-key-path> --key-id <installed-key-id>
   --trust-file <installed-update-trust.json>`. This verifies package signatures
   and payload pins and emits signed discovery metadata plus `publication.json`.
   It performs no uploads. Only explicitly supplied promoted releases are listed.
   Use `--launcher-notes-file <UTF-8-file>` for release-specific launcher notes
   (at most 16,384 characters). Unchanged runtime releases retain their own version.
3. Upload the four immutable metadata/payload objects specified by that receipt.
   Preserve historical artifacts and compatibility URLs. Extend the Worker's
   existing allowlist rather than removing older entries or repointing an
   immutable versioned URL; [Route list bindings](#route-list-bindings) says
   which binding takes the new routes. Worker configuration and publishing
   credentials remain on the publishing machine, outside release inputs.
4. Download all four objects through the actual public endpoint; verify their
   full sizes/SHA-256 and resumed ranges. Run an actual installed upgrade check.
5. Archive the signed catalog under its sequence, then promote its live feed
   object last (`online-updates/catalogs/playtest/catalog.json` for legacy, or
   `online-updates/catalogs/playtest/mw3-re/catalog.json` for MW3-RE). Verify
   the public readback and client discovery. Catalog responses use
   no-store/revalidation; immutable artifacts use long-lived caching. Retain old
   catalog evidence.

### Route list bindings

The allowlist is JSON text held in the Worker's text bindings (Variables and
Secrets). Each property is a public path and its value is the object's R2 `key`
and, for everything except a catalog, its exact `bytes`:

```json
{ "/launcher/1.0.80/1.0.80.zip": { "key": "online-updates/launcher/1.0.80/1.0.80.zip", "bytes": 123456789 } }
```

Cloudflare limits one text binding to 5 KB, which is 5,120 bytes, and refuses
to save a longer value (see
[Workers limits](https://developers.cloudflare.com/workers/platform/limits/#environment-variables)).
A release adds two routes of about 100 bytes each, so the list is spread over
several bindings that the Worker reads in this order:

1. `PUBLIC_OBJECTS`
2. `PUBLIC_OBJECTS_EXTRA`
3. `PUBLIC_OBJECTS_EXTRA_2`, `PUBLIC_OBJECTS_EXTRA_3` and so on, in number order

The first binding that lists a path decides it, so a later binding can add
routes but can never change one that an earlier binding already serves. Every
check on a route (path shape, `online-updates/` key, matching file name and
byte count) applies whichever binding it comes from.

When adding a release's routes:

- Add them to the highest-numbered binding that exists. Leave the earlier
  bindings exactly as they are.
- Before saving, count the bytes of the binding's new text (UTF-8 bytes, not
  characters). If it is over 5,120, leave that binding unchanged and start the
  next one: create a text binding with the next number, holding a JSON object
  with only the new routes. After `PUBLIC_OBJECTS_EXTRA` comes
  `PUBLIC_OBJECTS_EXTRA_2`; there is no `PUBLIC_OBJECTS_EXTRA_1`.
- Before creating the first numbered binding, deploy the current `worker.mjs`
  and check that a route from an existing binding still downloads. A Worker
  deployed from source older than this section ignores numbered bindings, so
  their routes would answer 404.
- Number the bindings without gaps. The Worker stops reading at the first name
  that is missing or empty, so routes in `PUBLIC_OBJECTS_EXTRA_3` are not served
  until `PUBLIC_OBJECTS_EXTRA_2` exists.
- Store each binding as plain text, not as a JSON-typed variable.
- A Worker can hold 64 variables and secrets in total on the Free plan and 128
  on the Paid plan. Moving the list out of bindings before that is a separate
  change, described in section 1B of the
  [portable and macOS release plan](../../docs/portable-and-macos-release-plan.md).

If a binding's text is not a JSON object, the Worker answers 503 "Invalid
delivery configuration" for every path that no earlier binding lists, and keeps
serving the paths that earlier bindings list. `PUBLIC_OBJECTS` must always
exist. A mistake in a new binding therefore shows up as a 404 or 503 on the new
routes in step 4, before the catalog is promoted. Until it is fixed, a request
for any unlisted path, such as `/`, also gets 503 instead of 404.

### MW3-RE feed rollout order

1. Deploy `worker.mjs` with `/channels/playtest/mw3-re/catalog.json` allowlisted
   in `PUBLIC_OBJECTS` alongside the existing `/channels/playtest/catalog.json`.
2. Build, upload, verify and promote the initial MW3-RE catalog at
   `/channels/playtest/mw3-re/catalog.json` using a sequence strictly higher
   than the live legacy catalog and a distinct public game version.
3. Only after the MW3-RE feed is live and verified, ship a compatible launcher
   release (>= 1.0.73) whose `online-updates.json` adds `mw3_re_catalog_url`.
4. Keep the legacy catalog and existing announcement feed on
   `/channels/playtest/catalog.json` so older launchers continue to self-update.

Catalogs expire **30 days** after issuance. Publish a freshly signed catalog
with a higher catalog sequence before expiry, even if product versions have not
changed. Expiry/offline errors never block playing an installed game. No
automatic catalog-renewal job has been created.

Fixture checks: `dotnet run --project tools/mw3-remaster-launcher-tests/LauncherChecks.csproj
 -c Release -- --online-updates-only`, `node --test tools/update-service/worker.test.mjs`,
and `python -m unittest tools/update-service/test_build_catalog.py`.
Real release checks and scope are recorded in
[the 1.0.38 release record](../../docs/archive/playtest-release-1.0.38-2026-10-25.md).

## Installed asset pack update checks

The launcher can be configured with a separate `asset-pack-updates.json`
using the same installed HTTPS origin and channel settings as the core
updater. The channel serves an RSA-PSS signed
`corecritical-asset-pack-catalog-v1` envelope signed with an installed trusted
key. Its signed payload includes `schema_version: 1`, `channel`, `sequence`,
`issued_utc`, `expires_utc`, and a `packs` list. Each entry declares:

- `id`, `game_id`, `version`, and `minimum_runtime_version` for the legacy runtime
- Optional `bundled_runtime_capabilities` maps capability IDs to required versions
  for MW3-RE, for example `{"prepared-mechs":1,"mesh-payload":7}`
- `archive` with `url`, `filename`, `bytes`, and `sha256`
- `installed_manifest_sha256s` with the exact `pack.json` digests of eligible
  published predecessor archives

Publish the catalog and the archives on the asset catalog Worker
(`tools/asset-catalog-service/`): the catalog is a static asset and archives are
served from R2 at `/packs/<release>/<file>.mw3pack`. An archive URL's origin must
be approved in the asset configuration. Increment the catalog sequence for every
new publication. Keep the stable manifest ID across releases and use a newer
numeric version. The launcher downloads the archive itself, with resume and
retry, and checks its size and SHA-256 against the signed entry before
installing. It then rechecks the predecessor, version and runtime under the game
lease. The cached archive is deleted after a successful install. An archive URL
that still needs a browser sign-in (an old catalog on the protected playtest
origin) falls back to opening the download page and installing from a file.
Only eligible installed packs are offered. An update preserves enablement and
priority, retains one rollback version and refuses activation while a game holds
its launch lease.

The option is off by default and appears in the MechWarrior 3 pack library
when the asset configuration is installed. The launcher uses the managed runtime
version for legacy installations. Bundled MW3-RE offers require an explicit
`bundled_runtime_capabilities` entry that matches the verified local runtime
descriptor. The package must also pass the runtime's format checks before
activation. The current public runtime feed
configuration and runtime archive size limit are unchanged. Run
`LauncherChecks --asset-pack-updates-only` for signed discovery and an
end-to-end in-place fixture upgrade with authored pack data.
