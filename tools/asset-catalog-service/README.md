# Asset catalog service

Source for the `core-critical-asset-catalog` Cloudflare Worker. It runs in
front of static assets (`run_worker_first: true`) on two hosts:

- **Public catalog host**
  (`https://core-critical-asset-catalog.jcblackwell84.workers.dev`): serves the
  signed asset pack catalog as a static asset at
  `/channels/<channel>/catalog.json` (`assets/` is not in Git; the signed file
  is produced during publication), and serves only reviewed, pinned pack
  archives from the `core-critical-playtests` R2 bucket at
  `/packs/<release>/<file>.mw3pack` (R2 key `packs/<release>/<file>.mw3pack`).
- **Protected playtest host** (`playtest.corecritical.dev/*`, zone
  `corecritical.dev`): guards the Access-protected R2 custom domain for the same
  bucket without touching Cloudflare Access tokens or exposing `ASSETS`/`PACKS`
  bindings. Unrelated protected paths (installers, tools, queries, Access
  endpoints) and one-level `/packs/` directory indexes and release listings
  (`index.html`, `packs.json`, `SHA256SUMS.txt`) pass through unchanged. The
  two existing private setup objects are pinned separately in the protected
  handler and are never exposed on the public host. Binary downloads must match
  their reviewed pin and have their origin `ETag` and
  byte count (`200` `Content-Length` or `206` `Content-Range` total) verified
  before streaming.

The Worker's ETag and byte-count checks enforce storage identity at delivery
time; the launcher still verifies every archive's size and SHA-256 against the
signed catalog before installing anything.

## Delivery allowlist and what is reachable

Only exact R2 keys pinned in `approved-packs.json` (`[byte_count, unquoted_etag]`)
are deliverable as `.mw3pack` archives on either host. Unlisted archives,
arbitrary names under `/packs/`, case or percent-encoded aliases, traversal
aliases, and `.mw3pack` paths (or disguised suffixes) outside `/packs/` on the
protected host are denied `404` with `Cache-Control: no-store` before any
backend request.

- **Historical URLs preserved:** the 38 existing immutable release archives are
  pinned in `approved-packs.json` so historical URLs continue working.
- **Independent reviewed admission:** adding any future archive requires a
  reviewed code change updating `approved-packs.json` before delivery. Do
  **not** generate or auto-import `approved-packs.json` from the live R2 bucket.
- **Public host isolation:** non-`/packs` paths go to static `ASSETS` only;
  public requests never pass through to the protected origin, and `installers/`,
  ISOs, patches, `/packs/` listings (`index.html`, `packs.json`,
  `SHA256SUMS.txt`) and `online-updates/` remain unreachable on the public host.
- **Protected host Access preservation:** `playtest.corecritical.dev/*` forwards
  to the Access-protected origin with `redirect: "manual"` on approved pack
  downloads, preserving Access redirects and errors without buffering bodies.

Launchers from 1.0.66 on already approve the public host in
`asset-pack-updates.json`, so a catalog whose archive URLs point there is
accepted by them too.

## Checks

```powershell
node --test tools/asset-catalog-service/worker.test.mjs
python -m unittest tools/asset-catalog-service/test_mech_release.py
```

## MW3 Remastered Models release path (fail-closed)

The official full-roster MW3 Remastered Models pack (`com.mw3remaster.mw5-mechs`
1.5.6) is governed by the independent reviewed exact archive lock in
`mech_release.py` (whole store file, exact byte count and SHA-256). There is no
automatic lock regeneration, bypass, version exception or trust in archive
metadata; any future archive change requires a deliberate code review replacing
the lock after comparing `#1144` `pack_store.verify` against the independent R4
authoring baseline.

- **Protected website upload and R1/R2 listings (`playtest.corecritical.dev`):**
  Use `mech_release.publish_protected_release` (or `publish_mech_archive` then
  `promote_protected_listings`) with an authenticated boto3-compatible client
  against bucket `core-critical-playtests`. It copies the source into a private
  temporary snapshot and verifies exact bytes and SHA-256 before any remote
  write, uploads via immutable multipart with `IfNoneMatch="*"` conditional
  completion and abort-on-failure, stream-verifies the remote `GET` body against
  the pin, and only then prepends the fixed approved row onto
  `packs/2026-10-21-r1` and `packs/2026-10-21-r2` (`index.html`, `packs.json`,
  `SHA256SUMS.txt`) using `IfMatch` ETags while preserving old rows and
  unrelated data.
- **Signed catalog deploy gate:** `wrangler.json` configures
  `"build": { "command": "python mech_release.py" }` so every Wrangler dry run
  and deploy fails closed if `assets/channels/playtest/catalog.json` drifts from
  the pinned `com.mw3remaster.mw5-mechs` 1.5.6 entry, has duplicate/case-aliased
  JSON keys, or lets another entry reuse the official archive namespace.
- **Prohibited practices:** Do **not** perform ad hoc raw uploads to R2
  (`wrangler r2 object put`, manual R2 dashboard uploads, raw `aws s3 cp` or
  unverified `put_object` calls), do **not** auto-generate or import
  `approved-packs.json` from the live bucket, do **not** hand-edit live listing
  files without ETag preconditions, and do **not** deploy prior `wrangler.json`
  configs or unguarded deployments that omit `approved-packs.json`,
  `run_worker_first: true`, the `playtest.corecritical.dev/*` route, or the
  `python mech_release.py` build hook. Keep all private assets and staged
  catalogs outside Git.

## Publish

Every step that changes the live service needs the owner's go-ahead. Use the
maintainer's authenticated Wrangler session and a private staging folder
outside Git.

1. **Stage.** Make a folder outside Git with `worker.mjs`,
   `approved-packs.json`, `mech_release.py`, this `wrangler.json` (add the
   account's `account_id`, keeping `routes`, `run_worker_first: true`, and the
   `build.command` hook intact), and `assets/` holding the current live
   `assets/_headers` and `assets/channels/playtest/catalog.json`. Check that the
   staged catalog's SHA-256 equals the live one:

   ```powershell
   curl.exe -s https://core-critical-asset-catalog.jcblackwell84.workers.dev/channels/playtest/catalog.json -o live.json
   ```

   Then run a dry run using `--cwd` on the staging folder, which must list the
   `PACKS` R2 binding, `ASSETS` binding, and `playtest.corecritical.dev/*`
   route:

   ```powershell
   npx --yes wrangler@4.151.0 deploy --cwd <staging-dir> --config wrangler.json --dry-run --outdir dry-run
   ```

2. **Deploy the Worker with the unchanged catalog.** Record the current
   version first (`npx wrangler@4.151.0 deployments list --cwd <staging-dir> --config wrangler.json`)
   for rollback, then run
   `npx --yes wrangler@4.151.0 deploy --cwd <staging-dir> --config wrangler.json`.
   Launchers see no change yet; both the public host and
   `playtest.corecritical.dev/*` enforce the reviewed allowlist.

3. **Check delivery.** For each archive in the catalog, request it through
   `https://core-critical-asset-catalog.jcblackwell84.workers.dev/packs/<release>/<file>`.
   `HEAD` must return the signed byte count. A full `GET` must match the
   signed SHA-256. `Range: bytes=<size-1024>-` with `If-Range: <ETag>` must
   return 206 with the right `Content-Range`. Check that
   `/packs/2026-10-21-r1/index.html` and `/installers/...` return 404 and that the
   catalog bytes are unchanged.

4. **Re-sign the catalog with the new URLs.** Keep every entry exactly as it
   is except `archive.url`, which changes host to
   `core-critical-asset-catalog.jcblackwell84.workers.dev`. Keep the same path,
   so the filename, byte count and SHA-256 stay the same. Use a new, higher
   `sequence`, a fresh `issued_utc` and an `expires_utc` no more than 31 days
   later, and sign with the installed trusted key. Verify the signature against
   the shipped `update-trust.json`. Run the launcher acceptance probe against
   the released launcher, the same way the 1.3.0 environment pack staging did:
   the same packs are offered to the same runtimes as before.

5. **Promote the catalog.** Put the signed file at
   `assets/channels/playtest/catalog.json` in the staging folder, run the dry
   run again, then deploy. Read the live catalog back and compare its SHA-256.

6. **Roll back** with `npx wrangler@4.151.0 rollback <previous-version-id>` if
   any check fails. Archives are immutable: never overwrite an existing R2 key
   with different bytes. A new pack version always gets a new `packs/<release>/`
   folder.
