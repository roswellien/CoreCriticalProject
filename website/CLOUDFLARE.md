# Cloudflare Pages publishing

The site uses the existing Cloudflare Pages project `core-critical` and its
`corecritical.dev` custom domain. Keep this project; the gallery references
media at the pinned deployment `a67a6e69.core-critical.pages.dev`.

The existing Pages project is connected to `roswellien/MW3Recomp-Private`.
Automatic production deployments use these settings:

| Setting | Value |
| --- | --- |
| Production branch | `main` |
| Root directory | `website` |
| Build command | `python3 build.py` |
| Build output directory | `dist` |
| Pages Functions directory | `functions` at the project root |

The function source is `website/functions/api/youtube-latest.js`. Cloudflare
Pages expects the `functions/` directory at the Pages project root, outside
the static output directory. Keep it in `website/`; `build.py` must not copy
it into `dist/`.

Before merging website changes into `main`, build and preview from this checkout
and confirm the homepage, navigation, MechLab pages, media gallery and YouTube
carousel. A push to `main` automatically builds and deploys the site. Verify
production at `corecritical.dev`. Do not create a replacement Pages project or
delete the pinned media deployment.

Cloudflare account access and API tokens are supplied by the maintainer and
stay outside Git. The old cross-repository MechLab workflow and template are
retired; the build reads `docs/mechlab/` directly. The source history remains in
`roswellien/corecritical-website`.

## Verified cutover

On October 28, 2026, release PR #75 promoted the source to `main` at
`f21105fa9d11b8b3fbc884affa3950b1c608885d`. The first deployment from this
repository succeeded:
[3b547114.core-critical.pages.dev](https://3b547114.core-critical.pages.dev).
The homepage, all 41 content pages, existing fallback routes, RSS and pinned
media returned HTTP 200. The YouTube Function returned its Atom feed on the
new deployment URL, and the browser rendered the carousel. Some subsequent
requests failed because YouTube returned HTTP 404 to the Function; the saved
carousel remains available. This upstream refresh limitation is tracked in
release checklist #74.

The production domain and pinned media deployment were retained. GitHub App
access is limited to selected repositories, including this private repository.
The legacy `CORECRITICAL_WEBSITE_DEPLOY_KEY` Actions secret and the old site's
"MechLab updates from game main" deploy key were deleted after verification.
No repository was made public.

## Admin crash report archive

The D1 database bound as `CRASH_REPORT_DB` stores normalized accepted crash
reports for the admin archive when the database allows it, in addition to the
existing private GitHub issue flow. A failed archive save doesn't stop GitHub
delivery; the issue says the report wasn't archived. Apply `migrations/0002_crash_report_archive.sql` to the production
D1 database before deploying code that writes or reads the archive.

Protect `corecritical.dev/admin/crash-reports*` and `corecritical.dev/admin/player-reports*`
(or `corecritical.dev/admin/*`) with a Cloudflare Access
self-hosted application. Enable the **One-time PIN** identity provider and add
an Allow policy for the email address or addresses that should administer the
archive. At sign-in, an allowed admin enters their email and Cloudflare sends a
single-use PIN to that inbox; the admin enters it on the Access login page.
The PIN expires after 10 minutes. An email address alone does not grant access.
See Cloudflare's [One-time PIN login guide](https://developers.cloudflare.com/cloudflare-one/integrations/identity-providers/one-time-pin/).

Set `CRASH_REPORT_ADMIN_EMAIL` to the same approved emails as the Access policy.
Separate multiple addresses with commas. An existing single address remains valid.
Also add `CRASH_REPORT_ACCESS_ISSUER` and `CRASH_REPORT_ACCESS_AUD` as Pages
production variables matching the Access application. The Pages Function also
verifies the signed Access JWT and exact match to an approved email before
reading D1. A direct Pages URL without a valid admin JWT returns no report data.
No Access token or private signing key is stored in the repository. D1 rows persist until manually
deleted with Wrangler; there is no automatic expiry or delete control in the
page. See the archive setup and deletion instructions in `README.md`.

## Player report endpoint

The Pages Functions in `website/functions/api/player-reports/index.js` (`POST /api/player-reports`)
and `website/functions/api/player-reports/media/[[path]].js`
(`GET /api/player-reports/media/<report-id>/<n>`) accept guided player problem reports from the
launcher, upload attached PNG/JPEG screenshots to R2, file GitHub issues in
`roswellien/CoreCriticalProject`, add each new issue to the user-owned GitHub Projects v2 board
with **Status = Backlog**, and archive report metadata (including optional Discord handles, which
are never sent to GitHub) in D1. Authenticated admins can review archived player reports at
`corecritical.dev/admin/player-reports`.

Before deploying, provision the R2 bucket, apply migration `0003` to the existing D1 database,
and configure the Pages bindings and variables:

- **R2 bucket**: create `corecritical-player-reports` and bind it to Pages as
  `PLAYER_REPORT_MEDIA` (declared in `wrangler.jsonc`).
- **D1 migration**: reuses the existing `CRASH_REPORT_DB` database (`corecritical-crash-reports`).
  Apply `migrations/0003_player_reports.sql` before deploying:

  ```powershell
  npx wrangler d1 execute corecritical-crash-reports --remote --file migrations/0003_player_reports.sql
  ```

- **Pages variables** (defaults declared in `wrangler.jsonc`):
  - `PLAYER_REPORT_REPOSITORY=roswellien/CoreCriticalProject`
  - `PLAYER_REPORT_PROJECT_ID=PVT_kwHODf7y6M4BpC8L`
  - `PLAYER_REPORT_STATUS_FIELD_ID=PVTSSF_lAHODf7y6M4BpC8LzhngSSM`
  - `PLAYER_REPORT_BACKLOG_OPTION_ID=f75ad846`
  - `PLAYER_REPORT_PER_IP_LIMIT` (default `5` per UTC day, returns HTTP 429 before reading the body).
  - `PLAYER_REPORT_MIN_INTERVAL_SECONDS` (default `60` seconds between accepted reports per IP and
    per installation, returns HTTP 429 with a `Retry-After` header).
  - Optional `PLAYER_REPORT_OVERFLOW_ISSUE_NUMBER`: leave unset until an overflow issue exists in
    `PLAYER_REPORT_REPOSITORY`. When unset and the global daily limit is hit, the endpoint returns
    HTTP 503 (`{"error":"daily report limit reached"}`) without burning per-IP or per-install
    counts; when set, overflow reports are posted as comments on that issue, skipped from the
    project board, and still subject to all per-IP and per-install limits.
  - Optional `PLAYER_REPORT_PER_INSTALL_LIMIT` (default `3` per UTC day, returns HTTP 429).
  - Optional `PLAYER_REPORT_DAILY_ISSUE_LIMIT` (default `25` per UTC day).
  - Optional `PLAYER_REPORT_MEDIA_BASE_URL` (default `https://corecritical.dev/api/player-reports/media`).

- **`PLAYER_REPORT_IP_SALT` secret**: required secret (generate 32+ random bytes and keep it outside
  Git). The Function hashes `CF-Connecting-IP` with `HMAC-SHA256(PLAYER_REPORT_IP_SALT, "<utc-day>|<ip>")`
  so raw IP addresses are never stored and daily rate-limit keys cannot be linked across days. If
  this secret is missing, the endpoint fails closed with HTTP 503. Set it in Pages before deploying:

  ```powershell
  npx wrangler pages secret put PLAYER_REPORT_IP_SALT --project-name core-critical
  ```

- **Recommended Cloudflare WAF rate-limiting rule**: as an edge defense layer that stops floods
  before the Pages Function runs or queries D1, add a Cloudflare WAF rate-limiting rule matching
  `URI Path equals /api/player-reports` (for example, 10 requests per 10 minutes per IP, block for
  1 hour).

- **`GITHUB_TOKEN` secret permissions**: the shared Pages secret `GITHUB_TOKEN` must grant:
  - **Issues: Read and write** on both `roswellien/corecritical-crash-reports` and
    `roswellien/CoreCriticalProject` (plus metadata read).
  - **Account-level Projects: Read and write** (user-owned Projects v2) so the Function can call
    `addProjectV2ItemById` and `updateProjectV2ItemFieldValue` to place new player reports in the
    Backlog column. If the board step fails (for example due to missing Projects permission), the
    GitHub issue is still kept and the error is recorded in `player_reports.board_error`.

References:

- [Pages monorepos](https://developers.cloudflare.com/pages/configuration/monorepos/)
- [Pages Functions](https://developers.cloudflare.com/pages/functions/get-started/)
- [Direct Upload](https://developers.cloudflare.com/pages/get-started/direct-upload/)

## Public server list

`GET /api/servers` lists the dedicated servers that run now, for the launcher. Server managers
(`tools/server-manager`) report to `POST /api/servers` every minute, and only for servers whose
operator switched that on. `POST /api/servers/ID/address` tells the address of one server that a
player selected.

- The list never holds an address, a port or a place. Somebody who selects a server does get its
  address, because the game needs it to connect.
- The address comes from the connection. Names are plain text from strangers: show them as text.
- `ping_estimate_ms` is worked out from the delays and places that Cloudflare knows of both ends.
  It is `null` when one of them is unknown.
- Nothing is stored about visitors. Counting how many addresses one asks for happens in
  Cloudflare's cache and is forgotten after 10 minutes.

It has a database of its own, bound as `SERVER_LIST_DB`. Until that exists, the list answers with
HTTP 503 and the rest of the site works as before. To set it up, in `website/`:

```powershell
npx --yes wrangler@4.151.0 d1 create corecritical-server-list
npx --yes wrangler@4.151.0 d1 execute corecritical-server-list --remote --file migrations/server-list/0001_server_hosts.sql
```

Then add the binding with the new database's id to `wrangler.jsonc`.

The free plan allows 100,000 written rows a day for the whole account. So there is room for 40
machines; the limits are in `functions/_lib/server-list/hosts.js`. To keep a machine out, put its
address into the variable `SERVER_LIST_BLOCKED_ADDRESSES` (several with commas); it is gone from
the list within 150 seconds.
