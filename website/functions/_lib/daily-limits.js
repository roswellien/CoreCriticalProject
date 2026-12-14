// Atomic UTC-day quota reservation helpers backed by D1.

export function utcDayString(now = new Date()) {
    return now.toISOString().slice(0, 10);
}

// Reserves one daily new-issue slot in the crash_issue_daily_limits table.
export async function reserveDailyIssueSlot(database, dailyIssueLimit, day = utcDayString()) {
    const row = await database
        .prepare(
            `
    INSERT INTO crash_issue_daily_limits (utc_day, issue_count)
    VALUES (?, 1)
    ON CONFLICT(utc_day) DO UPDATE SET issue_count = issue_count + 1
      WHERE issue_count < ?
    RETURNING issue_count
  `,
        )
        .bind(day, dailyIssueLimit)
        .first();
    return row !== null;
}

// Reads the current UTC-day report count for a named scope without modifying it.
export async function getScopedDailyCount(database, scope, day = utcDayString()) {
    const row = await database
        .prepare(
            `
    SELECT report_count
    FROM player_report_daily_limits
    WHERE utc_day = ? AND scope = ?
  `,
        )
        .bind(day, scope)
        .first();
    return row ? Number(row.report_count) : 0;
}

// Reserves one daily slot for a named scope ("global" or "install:<hash>") in the
// player_report_daily_limits table.
export async function reserveScopedDailySlot(database, scope, limit, day = utcDayString()) {
    const row = await database
        .prepare(
            `
    INSERT INTO player_report_daily_limits (utc_day, scope, report_count)
    VALUES (?, ?, 1)
    ON CONFLICT(utc_day, scope) DO UPDATE SET report_count = report_count + 1
      WHERE report_count < ?
    RETURNING report_count
  `,
        )
        .bind(day, scope, limit)
        .first();
    return row !== null;
}
