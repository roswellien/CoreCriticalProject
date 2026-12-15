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

// Reserves one daily slot for a named scope ("global", "ip:<key>", or "install:<hash>")
// in the player_report_daily_limits table.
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

// Releases a previously reserved daily slot for a scope without letting the count drop
// below zero.
export async function releaseScopedDailySlot(database, scope, day = utcDayString()) {
    await database
        .prepare(
            `
    UPDATE player_report_daily_limits
    SET report_count = report_count - 1
    WHERE utc_day = ? AND scope = ? AND report_count > 0
  `,
        )
        .bind(day, scope)
        .run();
}

// Reads the last accepted submission timestamp (UTC epoch ms) for a scope without
// modifying it.
export async function getLastSubmissionMs(database, scope) {
    const row = await database
        .prepare(
            `
    SELECT last_utc_ms
    FROM player_report_last_submission
    WHERE scope = ?
  `,
        )
        .bind(scope)
        .first();
    return row ? Number(row.last_utc_ms) : null;
}

// Atomically records nowMs as the last submission time for a scope only when no prior
// submission exists or the previous one is at least minIntervalMs old.
export async function reserveBurstSlot(database, scope, nowMs, minIntervalMs) {
    const cutoffMs = nowMs - minIntervalMs;
    const row = await database
        .prepare(
            `
    INSERT INTO player_report_last_submission (scope, last_utc_ms)
    VALUES (?, ?)
    ON CONFLICT(scope) DO UPDATE SET last_utc_ms = excluded.last_utc_ms
      WHERE player_report_last_submission.last_utc_ms <= ?
    RETURNING last_utc_ms
  `,
        )
        .bind(scope, nowMs, cutoffMs)
        .first();
    return row !== null;
}

// Deletes a burst row only when its timestamp still matches the reservation made by this
// request, so a newer reservation from another request is never cleared.
export async function releaseBurstSlot(database, scope, reservedUtcMs) {
    await database
        .prepare(
            `
    DELETE FROM player_report_last_submission
    WHERE scope = ? AND last_utc_ms = ?
  `,
        )
        .bind(scope, reservedUtcMs)
        .run();
}

// Removes expired burst rows so non-day-scoped burst keys do not linger in D1.
export async function pruneExpiredBurstSlots(database, olderThanUtcMs) {
    await database
        .prepare(
            `
    DELETE FROM player_report_last_submission
    WHERE last_utc_ms < ?
  `,
        )
        .bind(olderThanUtcMs)
        .run();
}
