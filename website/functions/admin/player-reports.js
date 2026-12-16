import { escapeHtml, renderAdminPage } from "../_lib/admin-page.js";
import { authorizeCrashReportAdmin } from "../_lib/crash-report-admin-auth.js";
import { CATEGORY_LABELS } from "../_lib/player-reports/validation.js";

const UUID_PATTERN = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;

function page(content, status = 200) {
    return renderAdminPage({
        title: "Player report archive · Core Critical",
        content,
        status,
        allowSameOriginImages: true,
    });
}

function failurePage(status, message) {
    return page(
        `<h1>Player report archive</h1><p class="error">${escapeHtml(message)}</p>`,
        status,
    );
}

function isSafeGitHubIssueUrl(url) {
    if (typeof url !== "string") return false;
    try {
        const parsed = new URL(url);
        return parsed.protocol === "https:" && parsed.hostname === "github.com";
    } catch {
        return false;
    }
}

function renderIssueLink(row) {
    if (row.overflow) {
        return `<span class="tag">Overflow</span>`;
    }
    if (isSafeGitHubIssueUrl(row.issue_url)) {
        const label = row.issue_number ? `#${row.issue_number}` : "GitHub issue";
        return `<a href="${escapeHtml(row.issue_url)}" rel="noreferrer">${escapeHtml(label)}</a>`;
    }
    return `<span class="muted">—</span>`;
}

function renderBoardStatus(row) {
    if (row.status === "failed") return `<span class="error">Not filed</span>`;
    if (row.status === "pending") return `<span class="muted">Pending</span>`;
    if (row.overflow) return `<span class="muted">Skipped (overflow)</span>`;
    if (row.board_error) return `<span class="error">Failed</span>`;
    return `<span class="tag">Backlog</span>`;
}

function listPage(reports) {
    const rows = reports
        .map((report) => {
            const categoryLabel = CATEGORY_LABELS[report.category] ?? report.category;
            const discordCell = report.discord
                ? `<span class="code">${escapeHtml(report.discord)}</span>`
                : `<span class="muted">—</span>`;
            return `<tr>
    <td><a href="/admin/player-reports?id=${encodeURIComponent(report.report_id)}">${escapeHtml(report.report_id)}</a></td>
    <td>${escapeHtml(report.created_utc)}</td>
    <td><span class="tag">${escapeHtml(categoryLabel)}</span></td>
    <td class="failure">${escapeHtml(report.title)}</td>
    <td>${renderIssueLink(report)}</td>
    <td>${discordCell}</td>
    <td>${escapeHtml(report.screenshot_count ?? 0)}</td>
    <td>${renderBoardStatus(report)}</td>
  </tr>`;
        })
        .join("");
    return page(`<header class="top"><div><h1>Player report archive</h1><p class="muted">Admin-only reports · newest 100</p></div><nav class="nav"><a href="/admin/crash-reports">← Crash reports</a></nav></header>
    ${
        reports.length
            ? `<section class="card"><table><thead><tr><th>Report ID</th><th>Reported (UTC)</th><th>Category</th><th>Title</th><th>Issue</th><th>Discord</th><th>Images</th><th>Board</th></tr></thead><tbody>${rows}</tbody></table></section>`
            : `<section class="card"><p>No player reports have been archived.</p></section>`
    }`);
}

function renderScreenshotsSection(reportId, screenshotCount) {
    const count = Number.isInteger(screenshotCount) ? Math.min(Math.max(screenshotCount, 0), 3) : 0;
    if (count === 0) {
        return `<section class="card"><h2>Screenshots</h2><p class="muted">No screenshots were attached to this report.</p></section>`;
    }
    const items = [];
    for (let index = 0; index < count; index++) {
        const mediaUrl = `/api/player-reports/media/${encodeURIComponent(reportId)}/${index}`;
        items.push(`<div class="screenshot-card">
        <a href="${escapeHtml(mediaUrl)}">Screenshot ${index + 1}</a>
        <img src="${escapeHtml(mediaUrl)}" alt="Player report screenshot ${index + 1}">
      </div>`);
    }
    return `<section class="card"><h2>Screenshots (${count})</h2><div class="screenshots">${items.join("")}</div></section>`;
}

function detailPage(row) {
    const categoryLabel = CATEGORY_LABELS[row.category] ?? row.category;
    const boardSection = row.board_error
        ? `<section class="card summary-banner"><strong>Board sync error</strong><p class="summary-text">${escapeHtml(row.board_error)}</p></section>`
        : "";
    const discordDisplay = row.discord
        ? `<span class="code">${escapeHtml(row.discord)}</span>`
        : `<span class="muted">Not provided</span>`;

    return page(`<header class="top"><div><h1>Player report</h1><p class="muted">ID ${escapeHtml(row.report_id)}</p></div><nav class="nav"><a href="/admin/player-reports">← All player reports</a><a href="/admin/crash-reports">Crash reports</a></nav></header>
    <section class="card">
      <strong>Title</strong>
      <p class="summary-text">${escapeHtml(row.title)}</p>
    </section>
    ${boardSection}
    <section class="details">
      <div><strong>Category</strong><span class="tag">${escapeHtml(categoryLabel)}</span></div>
      <div><strong>Reported (UTC)</strong>${escapeHtml(row.created_utc)}</div>
      <div><strong>GitHub issue</strong>${renderIssueLink(row)}</div>
      <div><strong>Board status</strong>${renderBoardStatus(row)}</div>
      <div><strong>Discord contact</strong>${discordDisplay}</div>
      <div><strong>Install hash</strong><span class="code">${escapeHtml(row.install_hash)}</span></div>
      <div><strong>Screenshots</strong>${escapeHtml(row.screenshot_count ?? 0)}</div>
    </section>
    ${row.status === "filed" ? renderScreenshotsSection(row.report_id, row.screenshot_count) : ""}`);
}

export async function onRequestGet({ request, env }) {
    const authorization = await authorizeCrashReportAdmin(request, env);
    if (!authorization.ok) return failurePage(authorization.status, authorization.message);
    if (!env.CRASH_REPORT_DB?.prepare) {
        return failurePage(503, "The report archive database is unavailable.");
    }

    const reportId = new URL(request.url).searchParams.get("id");
    try {
        if (reportId !== null) {
            if (!UUID_PATTERN.test(reportId)) {
                return failurePage(404, "Report not found.");
            }
            const report = await env.CRASH_REPORT_DB.prepare(
                `SELECT report_id, created_utc, install_hash, category, title, status,
                        issue_number, issue_url, overflow, discord, screenshot_count, board_error
                 FROM player_reports
                 WHERE report_id = ?`,
            )
                .bind(reportId.toLowerCase())
                .first();
            return report ? detailPage(report) : failurePage(404, "Report not found.");
        }

        const reports = await env.CRASH_REPORT_DB.prepare(
            `SELECT report_id, created_utc, install_hash, category, title, status,
                    issue_number, issue_url, overflow, discord, screenshot_count, board_error
             FROM player_reports
             ORDER BY created_utc DESC
             LIMIT 100`,
        ).all();
        return listPage(reports.results ?? []);
    } catch {
        return failurePage(503, "The report archive could not be read.");
    }
}
