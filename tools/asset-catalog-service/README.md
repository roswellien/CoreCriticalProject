# Asset catalog service

Source for the `core-critical-asset-catalog` Cloudflare Worker
(`https://core-critical-asset-catalog.jcblackwell84.workers.dev`). It serves:

- the signed asset pack catalog, as a static asset at
  `/channels/<channel>/catalog.json` (`assets/` is not in Git; the signed file
  is produced during publication); and
- pack archives from the `core-critical-playtests` R2 bucket at
  `/packs/<release>/<file>.mw3pack`, which maps to the R2 key
  `packs/<release>/<file>.mw3pack`.

The launcher reads the catalog, then downloads the archive itself. It verifies
the archive's size and SHA-256 against the signed catalog entry before it
installs anything, so the Worker only has to deliver bytes reliably: a strong
`ETag`, `HEAD`, and one open-ended `Range: bytes=N-` with `If-Range` for resume.

## What is public

Owner decision, 2026-12-05 (issue #852): every `.mw3pack` archive under
`packs/` may be public. Nothing else in the bucket is reachable. Only paths
matching `/packs/<release>/<file>.mw3pack` (one folder level; each part starts
with a letter or digit; letters, digits, `.`, `_` and `-` only) reach R2.
Installers, ISOs, patches, catalog snapshots (`index.html`, `packs.json`,
`SHA256SUMS.txt`) and `online-updates/` objects are not reachable. The
`playtest.corecritical.dev` Access policy is unchanged.

Launchers from 1.0.66 on already approve this host in `asset-pack-updates.json`,
so a catalog whose archive URLs point here is accepted by them too.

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
  unverified `put_object` calls), do **not** hand-edit live listing files
  without ETag preconditions, and do **not** deploy with an old `wrangler.json`
  that omits the `python mech_release.py` build hook. Keep all private assets
  and staged catalogs outside Git.

## Publish

Every step that changes the live service needs the owner's go-ahead. Use the
maintainer's authenticated Wrangler session and a private staging folder
outside Git.

1. **Stage.** Make a folder outside Git with `worker.mjs`, `mech_release.py`,
   this `wrangler.json` (add the account's `account_id`, keeping the
   `build.command` hook intact), and `assets/` holding the current live
   `assets/_headers` and `assets/channels/playtest/catalog.json`. Check that the
   staged catalog's SHA-256 equals the live one:

   ```powershell
   curl.exe -s https://core-critical-asset-catalog.jcblackwell84.workers.dev/channels/playtest/catalog.json -o live.json
   ```

   Then run a dry run, which must list the `PACKS` R2 and `ASSETS` bindings:

   ```powershell
   npx --yes wrangler@4.151.0 deploy --config wrangler.json --dry-run --outdir dry-run
   ```

2. **Deploy the Worker with the unchanged catalog.** Record the current
   version first (`npx wrangler@4.151.0 deployments list`) for rollback, then
   run `npx --yes wrangler@4.151.0 deploy --config wrangler.json`. Launchers see
   no change yet; the archives become reachable on the new path.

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
