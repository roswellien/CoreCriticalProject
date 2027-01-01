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
  handler and are never exposed on the public host.
  Binary downloads must match their reviewed pin and have their origin `ETag`
  and byte count (`200` `Content-Length` or `206` `Content-Range` total)
  verified before streaming.

The Worker's ETag and byte-count checks enforce storage identity at delivery
time; the launcher still verifies every archive's size and SHA-256 against the
signed catalog before installing anything.

## Delivery allowlist and what is reachable

Only exact R2 keys pinned in `approved-packs.json` (`[byte_count, unquoted_etag]`)
are deliverable as `.mw3pack` archives, on both hosts. Unlisted archives,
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
uses reviewed exact locks in `mech_release_locks.py` (re-exported by
`mech_release.py`). `wrangler.json`'s build command
(`python mech_release.py && python validate_asset_promotion.py`) checks
`assets/channels/playtest/catalog.json` on every Wrangler dry run and deploy.

- **Signed catalog lock (`OFFICIAL_MECH_RELEASE`, 1.5.7):** the entry launchers
  update to. It requires `thor-visual-muzzle: 1`, which launchers up to 1.0.77
  lack, so they are never offered 1.5.7. The gate fails if the entry drifts, if
  the JSON has duplicate or case-aliased keys, or if another entry reuses an
  official archive path, name or SHA-256.
- **Previous signed catalog lock (`PREVIOUS_OFFICIAL_MECH_RELEASE`, 1.5.6):**
  the entry that is live until 1.5.7 is promoted. The gate accepts an entry that
  matches one of the two locks in every field, never a mixture. This is what
  lets the Worker go live with the unchanged 1.5.6 catalog, and lets a rollback
  catalog be signed. `validate_asset_promotion.py` still refuses any catalog
  that is neither byte-identical to the live one nor signed with a higher
  sequence. Remove this lock in a reviewed change once 1.5.7 is live and no
  rollback is wanted. Keep the 1.5.6 pin in `approved-packs.json`.
- **Upload lock (`PROTECTED_MECH_RELEASE`, 1.5.7):** the same archive, for
  upload and for the protected page. `mech_release.publish_mech_archive` copies
  the source into a private temporary snapshot and verifies exact bytes and
  SHA-256 before any remote write, uploads via immutable multipart with
  `IfNoneMatch="*"` and abort-on-failure, and stream-verifies the remote `GET`
  body and strong multipart `ETag`. `mech_release.promote_protected_listings`
  verifies the remote archive again and then prepends the fixed approved row
  onto `packs/2026-10-21-r1` and `packs/2026-10-21-r2` (`index.html`,
  `packs.json`, `SHA256SUMS.txt`) using `IfMatch` ETags while preserving
  unrelated data. `mech_release.publish_protected_release` does both in one go.

### Going live with 1.5.7

Keep this order: launchers must never be offered an archive they cannot
download. Each step needs the owner's go-ahead and the
[Publish](#publish) rules below. Stop at the first failed check.

1. **Upload and read back.** Run `mech_release.publish_mech_archive` with an
   authenticated boto3-compatible client. It refuses an existing key; if the
   archive is already there, run `mech_release.verify_remote_archive` instead.
2. **Deploy the Worker with the unchanged live 1.5.6 catalog** (Publish steps 1
   and 2). The build output must say `1.5.6 verified`. Record the previous
   Worker version ID first.
3. **Check public delivery** (Publish step 3) of both 1.5.7 and 1.5.6: `HEAD`,
   full `GET` with SHA-256, and a resumed `Range`. The live catalog bytes must be
   unchanged.
4. **Wait until 1.0.79-preview or newer is the live launcher release.**
5. **List it on the protected page.** Not earlier: the row tells players to use
   1.0.79. Run `mech_release.promote_protected_listings`, then check `GET`,
   `HEAD` and `Range` through `playtest.corecritical.dev` with Access sign-in.
6. **Sign the new catalog.** Start from the live payload and replace only the
   `com.mw3remaster.mw5-mechs` entry with the values of `OFFICIAL_MECH_RELEASE`:
   version, `minimum_runtime_version`, archive, `installed_manifest_sha256s`
   (every earlier hash plus 1.5.6's own) and `bundled_runtime_capabilities`. Use
   a higher sequence and a lifetime of at most seven days.
7. **Test the signed catalog before anyone else sees it** (the acceptance probe
   in Publish step 4). The released 1.0.79 launcher with 1.5.6 installed must be
   offered 1.5.7, download it and install it. The 1.0.77 launcher must not be
   offered it and must still accept the other packs.
8. **Promote it** (Publish step 5). The build output must say `1.5.7 verified`.
   `1.5.6 verified` here means the wrong catalog is staged: stop.
9. **Read back.** The live catalog's SHA-256 must equal the signed file's.

**Rollback.** Before step 8, roll the Worker back to the recorded version;
launchers never saw a change. If step 5 already ran, the protected page link
returns 404 on a Worker version without the 1.5.7 pin. After step 8, do not
return to the old catalog file: launchers that saw the new sequence refuse an
older one. Keep the Worker, check that the 1.5.6 archive still downloads
(Publish step 3), sign the 1.5.6 entry again with a higher sequence, and promote
that. Launchers that already installed 1.5.7 keep it. Never delete or overwrite
either archive.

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

**1.5.6 and 1.5.7 retention:** keep the 1.5.6 archive for as long as any signed
catalog that names it is still valid or a rollback to it is possible. Do not
prune 1.5.7 between its upload and its catalog promotion, when no signed catalog
names it yet. Retain all existing pins in `approved-packs.json`. Pins do not
protect an archive from retention, and once the last signed catalog naming 1.5.6
has expired nothing else does. Before step 8, add
`packs/2026-12-23-mechs-r1/mw3-remastered-models-1.5.6.mw3pack` to
`rollback_keys` in the private retention config, and keep it there until the
previous lock is removed.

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
