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
