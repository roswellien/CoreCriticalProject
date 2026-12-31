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
  two existing private setup objects and any reviewed protected-only pack
  archives (such as `mw3-remastered-models-1.5.7.mw3pack`) are pinned
  separately in the protected handler and are never exposed on the public host.
  Binary downloads must match their reviewed pin and have their origin `ETag`
  and byte count (`200` `Content-Length` or `206` `Content-Range` total)
  verified before streaming.

The Worker's ETag and byte-count checks enforce storage identity at delivery
time; the launcher still verifies every archive's size and SHA-256 against the
signed catalog before installing anything.

## Delivery allowlist and what is reachable

Only exact R2 keys pinned in `approved-packs.json` (`[byte_count, unquoted_etag]`)
are deliverable as public `.mw3pack` archives; protected-only archives pinned
in `worker.mjs` (`PROTECTED_PACK_PINS`) are deliverable only on
`playtest.corecritical.dev` and are explicitly denied `404` on the public host
even if accidentally added to `approved-packs.json`. Unlisted archives,
arbitrary names under `/packs/`, case or percent-encoded aliases, traversal
aliases, and `.mw3pack` paths (or disguised suffixes) outside `/packs/` on the
protected host are denied `404` with `Cache-Control: no-store` before any
backend request.

- **Reviewed historical identities:** historical immutable release archives
  remain pinned in approved-packs.json. The retention gate preserves objects
  still referenced by current or valid signed catalogs; superseded objects may
  be archived to HEL and retired after verification. Do not remove or
  regenerate reviewed pins automatically.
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

The official full-roster MW3 Remastered Models pack (`com.mw3remaster.mw5-mechs`)
uses two independent reviewed exact archive locks in `mech_release_locks.py`
(re-exported by `mech_release.py`):

- **Public signed catalog lock (`OFFICIAL_MECH_RELEASE`, 1.5.6):** remains the
  official public catalog lock validated by `wrangler.json`'s build command
  (`python mech_release.py && python validate_asset_promotion.py`). Every
  Wrangler dry run and deploy fails closed if
  `assets/channels/playtest/catalog.json` drifts from the pinned 1.5.6 entry,
  has duplicate/case-aliased JSON keys, or lets another entry reuse the
  official or protected archive namespace.
- **Protected-only archive lock (`PROTECTED_MECH_RELEASE`, 1.5.7):** governs
  manual-download-only publication on `playtest.corecritical.dev`
  (`/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack`) via
  `mech_release.publish_protected_release` (or `publish_mech_archive` then
  `promote_protected_listings`) against bucket `core-critical-playtests`. It
  carries no public catalog metadata, copies the source into a private
  temporary snapshot and verifies exact bytes and SHA-256 before any remote
  write, uploads via immutable multipart with `IfNoneMatch="*"` conditional
  completion and abort-on-failure, stream-verifies the remote `GET` body and
  strong multipart `ETag` against the pin, and only then prepends the fixed
  approved row onto `packs/2026-10-21-r1` and `packs/2026-10-21-r2`
  (`index.html`, `packs.json`, `SHA256SUMS.txt`) using `IfMatch` ETags while
  preserving unrelated data.
- **Separate protected-only 1.5.7 publication steps:**
  1. Deploy the updated Worker with the unchanged public 1.5.6 catalog and
     unchanged `approved-packs.json` (never auto-generate pins).
  2. Run `mech_release.publish_protected_release` with an authenticated
     boto3-compatible client to upload, stream-verify, and update R1/R2
     protected listings.
  3. Verify `GET`, `HEAD`, and `Range` through `playtest.corecritical.dev` with
     Access auth, confirm `404` on the public host (including query requests),
     and confirm the live public 1.5.6 catalog bytes are unchanged.
- **Prohibited practices:** Do **not** perform ad hoc raw uploads to R2
  (`wrangler r2 object put`, manual R2 dashboard uploads, raw `aws s3 cp` or
  unverified `put_object` calls), do **not** auto-generate or import
  `approved-packs.json` from the live bucket, do **not** hand-edit live listing
  files without ETag preconditions, and do **not** deploy prior `wrangler.json`
  configs or unguarded deployments that omit `approved-packs.json`,
  `run_worker_first: true`, the `playtest.corecritical.dev/*` route, or the
  dual catalog validation build hook. Keep all private assets and staged
  catalogs outside Git.

## Publish

Every step that changes the live service needs the owner's go-ahead. Use the
maintainer's authenticated Wrangler session and a private staging folder
outside Git.

1. **Stage.** Make a folder outside Git with `worker.mjs`,
   `approved-packs.json`, `mech_release.py`, `mech_release_locks.py`,
   `validate_asset_promotion.py`, `release_retention.py`,
   `reconcile_playtest.py`, `retention_listings.py`,
   `retention_storage.py`, exact repository `tools/github/verify_discord_release_catalog.ps1`
   and `tools/mw3-remaster-launcher/update-trust.json` copied beside the scripts,
   and this `wrangler.json` (add the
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
   `sequence`, a fresh `issued_utc` and an `expires_utc` no more than seven days
   later, and sign with the installed trusted key. Verify the signature against
   the shipped `update-trust.json`. Run the launcher acceptance probe against
   the released launcher, the same way the 1.3.0 environment pack staging did:
   the same packs are offered to the same runtimes as before.

5. **Promote the catalog.** Put the signed file at
   `assets/channels/playtest/catalog.json` in the staging folder, run the dry
   run again, then deploy. The build command verifies both signatures against
   the shipped trust, compares the actual live sequence and enforces seven days
   for a newly issued catalog. A byte-identical still-valid legacy envelope is
   allowed until its original expiry. Read the live catalog back and compare
   its SHA-256. Before any quiet week crosses the expiry, the maintainer must
   refresh the unchanged entries using the existing approved signing and
   deployment workflow (start at least 48 hours before expiry). Use the next
   higher sequence and identical archive hashes/URLs. An hourly retention
   warning at 48 hours is a backstop, not automatic signing. Downloads started
   near expiry may need a fresh catalog before installation; do not revoke an
   already signed catalog or remove its referenced archives early.

6. **Roll back** with `npx wrangler@4.151.0 rollback <previous-version-id>` if
   any check fails. Archives are immutable: never overwrite an existing R2 key
   with different bytes. A new pack version always gets a new `packs/<release>/`
   folder.
## Playtest retention

**Protected-only 1.5.7 retention:** Private 1.5.7
(`packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack`) is served
only via Access-protected `playtest.corecritical.dev` listings
(`packs/2026-10-21-r1` and `packs/2026-10-21-r2`). Never record it as a public
pack promotion in the signed catalog, `approved-packs.json`, or public pack
promotion receipts, never prune it during retention reconciliation, and retain
all existing old public pins in `approved-packs.json`.

After a successful signed catalog promotion, run the common maintainer
reconciliation described in [the release process](../../docs/launcher-and-website-release.md#post-promotion-playtest-storage-retention).
The command is read-only by default:

    python tools/asset-catalog-service/reconcile_playtest.py --config <private-config.json>

The configuration is private publication evidence, outside the checkout. It
must contain schema_version 1, the exact authorized R2 S3 HTTPS account endpoint,
routes (verified public URL to exact R2 object-key mapping from publication
receipts/Worker configuration), artifacts (verified publication receipts for
manual installer/update and optional pack rows), archive_host (existing SSH
alias), asset_archive_root and release_archive_root (distinct existing absolute
private mode-0700 directories), and
all_publishers_coordinated (false until every writer participates in the
shared lock), and signed_history_complete (false until the maintainer has
verified that the sequence-addressed catalog archive contains every previously
issued envelope that could still be valid, including both update routes and the
static asset Worker catalog). A missing archival object is not proof that an
envelope was never published. Recover and verify missing signed envelopes from
authorized publication receipts or staged releases before enabling this flag;
if recovery is impossible, keep apply disabled until the original maximum
validity window passes with no unarchived publication. No credential belongs
in this file. Each artifact receipt is
an object with key, bytes, sha256, etag (unquoted), modified (timestamp),
family (["pack", canonical_pack_id] or ["release", product, os, architecture]),
version (numeric three-part version, optionally -preview), role (pack,
metadata, payload, installer, manual, instructions, checksums), and sequence
(positive verified promotion sequence). Optional rollback_keys are explicit
additional exact keys. asset_archive_indexes and release_archive_indexes are
lists of root-relative historical HEL archive receipt files; exact original
key, size, ETag, expected SHA and verified destination readback are required
before adopting an existing archive copy. canonical_pack_keys selects the
exact reviewed current encoding for a manually promoted pack when more than
one approved key shares its newest version; defer ambiguous candidates rather
than guessing.

Both signed launcher routes and the signed asset catalog must be verified
against the shipped trust keys. An absent separate native route is **not**
retirement proof by itself. If the maintainer has verified the shipped current
launcher package uses the bundled runtime with no separate route, its reviewed
bundled_native_receipt may record catalog_sequence, launcher_payload_sha256,
verified_packaged_online_updates (the exact verified installed configuration),
and packaged_config_verified true. The receipt must match the current signed
launcher payload and sequence, and the installed configuration must omit
mw3_re_catalog_url. Every archived signed catalog must still be checked.

Use the maintainer's authenticated boto3-compatible client (standard credential
provider; dependency supplied by maintainer). For actual served listing readback,
provide a separately authorized Cloudflare Access service credential in process
as CORECRITICAL_PLAYTEST_ACCESS_CLIENT_ID and
CORECRITICAL_PLAYTEST_ACCESS_CLIENT_SECRET. Do not use the playtester-management
API token for R2 or site authentication. Without authorized readback, pruning
defers.

After approval of guarded live operation, wrap the complete maintainer
publication command (including recording exact newly promoted receipts into
the private configuration):

    python tools/asset-catalog-service/reconcile_playtest.py --config <private-config.json> --apply --publish-command <publisher-executable> <args>

The driver automatically reconciles after the command succeeds. It performs a
scoped conditional create/write/delete scratch probe, acquires the shared
publication lock, cryptographically verifies and conditionally archives the
exact current signed envelopes under their sequence-addressed R2 history keys,
runs the selected publisher without shell evaluation, archives the promoted
signed envelopes, then re-reads evidence, reconciles the six protected listing objects with IfMatch
and exact readback, archives all superseded asset and release bytes to their separate HEL roots, verifies served
listings and exact still-eligible objects under the lock, and conditionally
deletes only those objects. A separate invocation with --apply and no publish
command retries a deferred cleanup. Never pass --apply when the publisher
coordination flag is unverified, or the endpoint's conditional operations are
unsupported or signed catalog history coverage is not established. Do not
replace it with a prefix/age lifecycle rule, manually
delete a lock held by another writer, or ignore a partial write/rollback
error. A stale lock must be investigated by the maintainer; no automatic steal.

A dry-run or branch test is not evidence that live deletion has been enabled.
The initial apply requires the owner's explicit rollout approval; if HEL,
signed catalog, listing, credential or lock verification fails, retain the R2
source and record the deferred reason. The hourly retention check remains a
retry/backstop until the post-promotion hook has been verified. Test with the
synthetic client and archive fixtures:

    python -m unittest tools/asset-catalog-service/test_mech_release.py tools/asset-catalog-service/test_release_retention.py
