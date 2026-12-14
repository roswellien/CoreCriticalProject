// D1 rate-limit reservations and durable archive writes for player reports.

import { getScopedDailyCount, reserveScopedDailySlot } from "../daily-limits.js";

export async function reservePlayerReportQuota(
    database,
    { installHash, perInstallLimit, dailyIssueLimit, overflowIssueNumber },
) {
    const installScope = `install:${installHash}`;

    // Reject already-limited installations before touching the global daily quota so
    // repeated 429s from one installation cannot drain other players' global slots.
    const currentInstallCount = await getScopedDailyCount(database, installScope);
    if (currentInstallCount >= perInstallLimit) {
        return {
            allowed: false,
            status: 429,
            error: "Daily report limit reached for this installation.",
        };
    }

    // Reserve the global slot before the per-install slot so hitting the global cap
    // without an overflow issue returns 503 without costing the player a daily report.
    const withinGlobalLimit = await reserveScopedDailySlot(database, "global", dailyIssueLimit);
    const isOverflow = !withinGlobalLimit;
    if (isOverflow && overflowIssueNumber === null) {
        return {
            allowed: false,
            status: 503,
            error: "daily report limit reached",
        };
    }

    const withinInstallLimit = await reserveScopedDailySlot(
        database,
        installScope,
        perInstallLimit,
    );
    if (!withinInstallLimit) {
        return {
            allowed: false,
            status: 429,
            error: "Daily report limit reached for this installation.",
        };
    }

    return { allowed: true, isOverflow };
}

// Persists the report (including any private Discord contact) before R2 uploads or
// GitHub calls so a later D1 outage cannot lose the contact after an issue is filed.
export async function insertPendingPlayerReport(database, record) {
    await database
        .prepare(
            `
    INSERT INTO player_reports (
      report_id, created_utc, install_hash, category, title, status,
      discord, screenshot_count
    ) VALUES (?, ?, ?, ?, ?, 'pending', ?, ?)
  `,
        )
        .bind(
            record.reportId,
            record.createdUtc,
            record.installHash,
            record.category,
            record.title,
            record.discord,
            record.screenshotCount,
        )
        .run();
}

export async function markPlayerReportFiled(database, record) {
    await database
        .prepare(
            `
    UPDATE player_reports
    SET status = 'filed',
        issue_number = ?,
        issue_url = ?,
        overflow = ?,
        board_error = ?
    WHERE report_id = ?
  `,
        )
        .bind(
            record.issueNumber,
            record.issueUrl,
            record.overflow ? 1 : 0,
            record.boardError,
            record.reportId,
        )
        .run();
}

export async function markPlayerReportFailed(database, reportId) {
    await database
        .prepare(
            `
    UPDATE player_reports
    SET status = 'failed'
    WHERE report_id = ?
  `,
        )
        .bind(reportId)
        .run();
}
