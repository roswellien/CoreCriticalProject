# Core Critical website

The live site is [corecritical.dev](https://corecritical.dev), hosted by the
existing Cloudflare Pages project `core-critical`. Website source lives in this
repository's `website/` directory. Cloudflare builds production from this
repository's `main` branch, with `website/` as its project root. Merging reviewed
website changes into `main` automatically deploys the site.

## Build and preview

From `website/`, build the static pages and MechLab news:

```powershell
python build.py
```

The equivalent command from the repository root is `python website/build.py`.
The build reads public dated notes from `docs/mechlab/` in this repository and
generates the homepage updates, `news.html`, dated `updates/` pages and `feed.xml`.
It also generates the media gallery from the metadata in `website/data/`.
The mech authoring guide is rendered from `docs/modding/` into `dist/modding/`.
Edit those Markdown pages, not the generated HTML. Its renderer uses the shared
reading-page frame and supports fenced code, flat lists, tables, headings, bold,
code spans and links. Guide-local `.md` links become `.html` links; raw HTML is
escaped. Keep a blank line between blocks. Check the renderer and local links with
`python -m unittest discover -s website/tests -p "test_*.py"` from the repository root.
Original footage remains at the already-published URLs in
`data/media-assets.json`; the build does not download or package it.

To preview the site and its YouTube Pages Function, run Wrangler from
`website/` after building:

```powershell
Set-Location website
npx --yes wrangler@4.151.0 pages dev dist
```

Wrangler serves the static build and discovers the Function in `website/functions/`.
For a static-only preview, use `python -m http.server 4173 --directory dist`
from `website/`.

## Web-sized images and fonts

Pages load WebP images and WOFF2 fonts generated from the original PNG plates and
TTF fonts, which stay in the repository as the source. After replacing or adding an
original, regenerate the web files from the repository root and commit them:

```powershell
pip install pillow fonttools brotli
python website/tools/optimize_assets.py
```

New artwork must be listed in the script and referenced as `.webp` with a
`srcset`. Fonts are converted without subsetting, so the Orbitron and Russo One
Reserved Font Names remain valid. The Mod Studio tour links each screenshot to its
full-quality PNG.

## Publish

The existing `core-critical` Pages project is connected to this repository with
`website/` as its root directory, `python3 build.py` as its build command and
`dist` as its output directory. The Pages Function stays in the project root
(`website/functions/`), outside `dist/`. After a production deploy, verify
[corecritical.dev](https://corecritical.dev). See
[CLOUDFLARE.md](CLOUDFLARE.md) for deployment details and the
[launcher and website release checklist](../docs/launcher-and-website-release.md)
for the manual Wrangler deployment command.

The media gallery uses files and hashes in `data/media-assets.json` that are
hosted on the existing pinned Pages deployment. Keep that deployment available;
the migration does not recreate or remove it.

The maintainer supplies Cloudflare access through the existing account or a
local Wrangler login. Keep API tokens outside Git.
The legacy cross-repository MechLab publishing bridge is retired. Future site
and dated MechLab changes publish from this repository's `main` branch.

## Content and boundaries

Only dated `docs/mechlab/YYYY-MM-DD.md` notes feed the development news. The
build does not call GitHub APIs, create a copied `data/mechlab.json`, or need a
cross-repository deploy key. Do not add original game media, generated game
code, Cloudflare tokens or signing credentials to this tree.

The site pages are static HTML/CSS/JavaScript; the Pages Function in
`functions/api/crash-reports.js` is the server-side crash-report endpoint.
`python build.py` does not publish or change DNS.

## Crash report endpoint

Reports are sent only after the player enables automatic sending or approves a
one-time prompt. The endpoint targets a dedicated private repository such as
`roswellien/corecritical-crash-reports`, groups specific failures by engine
mode, exit code and message, reopens closed matching issues, and adds issues to
the configured Project V2 board through that board's built-in auto-add
workflow. The generic unexpected-exit message is never grouped. Reports from a
clean exit (exit code 0) are accepted only when the game's problems log they
carry holds at least one warning or error line (`[<seconds>] W ...` or
`[<seconds>] E ...`; its setup header lines alone don't count), and are titled
"Problems" instead of "Crash". As for crashes, the launcher sets the failure
summary: for these, the first error line (or first warning) logged after the
game's first frame, so they group by problem like crashes. The service only
requires it to be non-blank; like the logs, it is the client's word. They share the
daily new-issue limit with crash reports; if they start crowding out crashes,
lower their share or give them a limit of their own. The launcher
displays a short report ID, not a private GitHub URL.

New crash issues are capped at 20 per UTC day by default. The cap is reserved
atomically in D1; reports beyond it are comments on one configured overflow
issue, without full logs. Matching issues include full logs for only their
first three repeats. The admin D1 archive retains each accepted report's
bounded logs until the maintainer deletes it (see below). Create the private
report repository, a private overflow issue in it, and a D1 database before
enabling production reporting. Apply a Cloudflare rate-limit rule to
`/api/crash-reports` as well.

In the Project V2 board, enable its **Auto-add to project** workflow for the
private crash-report repository with the filter `is:issue`. The overflow issue
must already be on the board; manually add it if it was created before this
workflow was enabled. GitHub auto-add workflows do not backfill existing issues.

Configure the `core-critical` Pages production environment with:

- `CRASH_REPORT_REPOSITORY=roswellien/corecritical-crash-reports`.
- `CRASH_REPORT_OVERFLOW_ISSUE_NUMBER`, the private repository's overflow issue number.
- Optional `CRASH_REPORT_DAILY_ISSUE_LIMIT` (defaults to `20`, maximum `1000`).
- Create a D1 database, apply the migration from `website/`, and bind it to
  Pages as `CRASH_REPORT_DB`:

  ```powershell
  npx wrangler d1 create corecritical-crash-reports
  npx wrangler d1 execute corecritical-crash-reports --remote --file migrations/0001_crash_issue_daily_limits.sql
  npx wrangler d1 execute corecritical-crash-reports --remote --file migrations/0002_crash_report_archive.sql
  ```

- A `GITHUB_TOKEN` secret with issue read/write access to the private report
  repository only. A fine-grained token can be restricted to this one repo;
  Project access is handled by GitHub's built-in auto-add workflow.

Keep the GitHub token in the Pages secret store and outside Git. The server
requires all configuration, including D1 and the overflow issue, and fails
visibly when any part is missing. Run endpoint checks from `website/` with
`npm test`.

### Admin crash report archive

Accepted reports are also stored as normalized JSON in the server-only D1
table `crash_report_archive` when the database allows it. GitHub delivery
doesn't depend on it; an issue for a report that couldn't be archived says so.
The GitHub issue flow remains active for triage.
Open `https://corecritical.dev/admin/crash-reports` to review the latest 100
reports and open a report's hardware, settings, pack metadata and separate
line-preserving log sections. Dynamic report text is HTML-escaped. The page
does not generate public or static report documents.

Before enabling the archive in production, configure a Cloudflare Access
self-hosted application for `corecritical.dev/admin/crash-reports*`. Enable
Cloudflare's **One-time PIN** login method and create an Allow policy for the
admin email address or addresses. When an allowed admin visits the archive,
Access asks for their email and sends a single-use PIN to that inbox. The admin
enters the PIN on the Access login page before the archive opens. Cloudflare
PINs expire after 10 minutes. An email address by itself does not grant access;
the visitor must complete the PIN login and the Pages Function must also
validate the resulting signed Access token. An identity provider can be enabled
as an alternative login method if desired.

Add each approved admin email to the archive's Access Allow policy. Set
`CRASH_REPORT_ADMIN_EMAIL` to the same addresses as a comma-separated list.
An existing single address remains valid. Configure the remaining Pages
production variables to match the Access application.

- `CRASH_REPORT_ACCESS_ISSUER=https://<team>.cloudflareaccess.com`.
- `CRASH_REPORT_ACCESS_AUD=<application-audience-tag>`.
- `CRASH_REPORT_ADMIN_EMAIL=<admin-email>[,<admin-email>...]`.

The Pages Function independently verifies the Access JWT signature, issuer,
audience, expiration and exact match to an approved admin email before querying
D1. The Access application provides the login flow. Its signed JWT reaches the
function as
`Cf-Access-Jwt-Assertion`. Keep the app's email allow policy and the function's
email variable aligned. Requests through a Pages preview or direct Pages URL
without a valid admin JWT receive no report data. D1 remains bound only to
Pages server code; Cloudflare account administrators can still access the
database through their Cloudflare account permissions.

Archive records, including bounded logs, are retained until the maintainer
deletes them. There is no automatic expiry or delete control in the page.
To remove a report, use an authorized Wrangler session:

```powershell
npx wrangler d1 execute corecritical-crash-reports --remote --command "DELETE FROM crash_report_archive WHERE report_id = '<report-id>';"
```
