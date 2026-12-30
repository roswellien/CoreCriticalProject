// D1 rate-limit reservations and durable archive writes for player reports.

import {
    getLastSubmissionMs,
    getScopedDailyCount,
    pruneExpiredBurstSlots,
    releaseBurstSlot,
    releaseScopedDailySlot,
    reserveBurstSlot,
    reserveScopedDailySlot,
    utcDayString,
} from "../daily-limits.js";

function parseIpv4Octets(value) {
    const parts = value.split(".");
    if (parts.length !== 4) return null;
    const octets = [];
    for (const part of parts) {
        if (!/^(?:0|[1-9]\d{0,2})$/.test(part)) return null;
        const octet = Number(part);
        if (octet > 255) return null;
        octets.push(octet);
    }
    return octets;
}

function parseIpv6Side(part, allowTrailingIpv4) {
    if (part === "") return [];
    const segments = part.split(":");
    const groups = [];
    for (let index = 0; index < segments.length; index++) {
        const segment = segments[index];
        const isLastSegment = index === segments.length - 1;
        if (isLastSegment && allowTrailingIpv4 && segment.includes(".")) {
            const octets = parseIpv4Octets(segment);
            if (octets === null) return null;
            groups.push((octets[0] << 8) | octets[1], (octets[2] << 8) | octets[3]);
            continue;
        }
        if (!/^[0-9a-f]{1,4}$/.test(segment)) return null;
        groups.push(Number.parseInt(segment, 16));
    }
    return groups;
}

function parseIpv6Groups(value) {
    if (!value.includes(":")) return null;
    const halves = value.split("::");
    if (halves.length > 2) return null;

    if (halves.length === 1) {
        const groups = parseIpv6Side(halves[0], true);
        return groups !== null && groups.length === 8 ? groups : null;
    }

    const leftGroups = parseIpv6Side(halves[0], false);
    const rightGroups = parseIpv6Side(halves[1], true);
    if (leftGroups === null || rightGroups === null) return null;

    const zeroGroupCount = 8 - (leftGroups.length + rightGroups.length);
    if (zeroGroupCount < 1) return null;
    return [...leftGroups, ...new Array(zeroGroupCount).fill(0), ...rightGroups];
}

// Canonicalizes client IPs before hashing so IPv4-mapped IPv6 addresses share the IPv4
// limit and clients cannot bypass limits by rotating host bits inside an IPv6 /64.
export function normalizeClientNetwork(ip) {
    if (typeof ip !== "string") return null;
    const trimmed = ip.trim();
    if (!trimmed) return null;

    if (!trimmed.includes(":")) {
        const octets = parseIpv4Octets(trimmed);
        return octets === null ? null : octets.join(".");
    }

    const groups = parseIpv6Groups(trimmed.toLowerCase());
    if (groups === null) return null;

    const isIpv4Mapped =
        groups[0] === 0 &&
        groups[1] === 0 &&
        groups[2] === 0 &&
        groups[3] === 0 &&
        groups[4] === 0 &&
        groups[5] === 0xffff;
    if (isIpv4Mapped) {
        const octets = [
            (groups[6] >> 8) & 0xff,
            groups[6] & 0xff,
            (groups[7] >> 8) & 0xff,
            groups[7] & 0xff,
        ];
        return octets.join(".");
    }

    const prefix = groups
        .slice(0, 4)
        .map((group) => group.toString(16))
        .join(":");
    return `${prefix}::/64`;
}

async function hmacSha256Hex(salt, message) {
    const encoder = new TextEncoder();
    const key = await crypto.subtle.importKey(
        "raw",
        encoder.encode(salt),
        { name: "HMAC", hash: "SHA-256" },
        false,
        ["sign"],
    );
    const signature = await crypto.subtle.sign("HMAC", key, encoder.encode(message));
    return [...new Uint8Array(signature)]
        .map((byte) => byte.toString(16).padStart(2, "0"))
        .join("");
}

// Key per-IP daily limits on a daily HMAC-SHA256 digest of the canonical client network
// so raw IPs are never persisted and keys from different UTC days cannot be correlated.
export async function deriveDailyIpKey(salt, utcDay, clientIp) {
    const network = normalizeClientNetwork(clientIp);
    if (network === null) {
        throw new Error("Invalid client IP address.");
    }
    return hmacSha256Hex(salt, `${utcDay}|${network}`);
}

// Key burst rows without a UTC day so midnight cannot reset the burst interval; expired
// rows are pruned opportunistically so this key is not kept long-term.
export async function deriveBurstIpKey(salt, clientIp) {
    const network = normalizeClientNetwork(clientIp);
    if (network === null) {
        throw new Error("Invalid client IP address.");
    }
    return hmacSha256Hex(salt, `burst|${network}`);
}

function computeRetryAfterSeconds(lastUtcMs, nowMs, minIntervalSeconds) {
    if (lastUtcMs === null) return minIntervalSeconds;
    const remainingMs = lastUtcMs + minIntervalSeconds * 1000 - nowMs;
    if (remainingMs <= 0) return 1;
    return Math.ceil(remainingMs / 1000);
}

async function runRefundStep(description, step) {
    try {
        await step();
    } catch (error) {
        console.error(
            `Player report quota refund (${description}) failed:`,
            error?.message ?? String(error),
        );
    }
}

async function refundSenderReservations(
    database,
    { ipDailyScope, installScope, ipBurstScope, nowMs, utcDay },
) {
    await runRefundStep("per-IP daily count", () =>
        releaseScopedDailySlot(database, ipDailyScope, utcDay),
    );
    await runRefundStep("per-install daily count", () =>
        releaseScopedDailySlot(database, installScope, utcDay),
    );
    // Deleting the burst rows written by this request is safe because any previous
    // timestamp was already older than the burst interval (otherwise reservation would
    // have failed), and matching last_utc_ms ensures a newer row is never removed.
    await runRefundStep("IP burst row", () => releaseBurstSlot(database, ipBurstScope, nowMs));
    await runRefundStep("install burst row", () => releaseBurstSlot(database, installScope, nowMs));
}

// Read-only IP rate-limit check run before parsing the request body so over-limit or
// bursting senders are rejected without buffering up to 8 MiB of multipart data.
export async function checkIpRateLimits(
    database,
    {
        dailyIpKey,
        burstIpKey,
        perIpLimit,
        minIntervalSeconds,
        nowMs = Date.now(),
        utcDay = utcDayString(new Date(nowMs)),
    },
) {
    const ipDailyScope = `ip:${dailyIpKey}`;
    const ipBurstScope = `ip:${burstIpKey}`;

    const currentIpCount = await getScopedDailyCount(database, ipDailyScope, utcDay);
    if (currentIpCount >= perIpLimit) {
        return {
            allowed: false,
            status: 429,
            error: "Daily report limit reached for this network.",
        };
    }

    const lastIpSubmissionMs = await getLastSubmissionMs(database, ipBurstScope);
    const minIntervalMs = minIntervalSeconds * 1000;
    if (lastIpSubmissionMs !== null && lastIpSubmissionMs > nowMs - minIntervalMs) {
        return {
            allowed: false,
            status: 429,
            retryAfterSeconds: computeRetryAfterSeconds(
                lastIpSubmissionMs,
                nowMs,
                minIntervalSeconds,
            ),
            error: "Please wait before submitting another report.",
        };
    }

    return { allowed: true };
}

export async function reservePlayerReportQuota(
    database,
    {
        dailyIpKey,
        burstIpKey,
        installHash,
        perIpLimit,
        perInstallLimit,
        minIntervalSeconds,
        dailyIssueLimit,
        overflowIssueNumber,
        nowMs = Date.now(),
        utcDay = utcDayString(new Date(nowMs)),
    },
) {
    const ipDailyScope = `ip:${dailyIpKey}`;
    const ipBurstScope = `ip:${burstIpKey}`;
    const installScope = `install:${installHash}`;
    const minIntervalMs = minIntervalSeconds * 1000;

    // When no overflow issue is configured, check the global cap before consuming per-IP
    // or per-install slots so a 503 burns neither count.
    if (overflowIssueNumber === null) {
        const currentGlobalCount = await getScopedDailyCount(database, "global", utcDay);
        if (currentGlobalCount >= dailyIssueLimit) {
            return {
                allowed: false,
                status: 503,
                error: "daily report limit reached",
            };
        }
    }

    // Prune expired burst timestamps opportunistically so day-independent burst keys are
    // not retained in D1 longer than needed for burst enforcement.
    try {
        await pruneExpiredBurstSlots(database, nowMs - 2 * minIntervalMs);
    } catch (error) {
        console.error("Player report burst-row prune failed:", error?.message ?? String(error));
    }

    // Reserve limits in strict order: IP burst, install burst, per-IP daily, per-install
    // daily, then global. Putting per-sender limits ahead of global ensures repeated 429s
    // never drain other players' global slots and that overflow reports still obey all
    // per-IP and per-install limits. Earlier reservations are intentionally not refunded
    // when a later check returns 429 (simpler, and fails closed against abuse).
    const withinIpBurst = await reserveBurstSlot(database, ipBurstScope, nowMs, minIntervalMs);
    if (!withinIpBurst) {
        const lastIpSubmissionMs = await getLastSubmissionMs(database, ipBurstScope);
        return {
            allowed: false,
            status: 429,
            retryAfterSeconds: computeRetryAfterSeconds(
                lastIpSubmissionMs,
                nowMs,
                minIntervalSeconds,
            ),
            error: "Please wait before submitting another report.",
        };
    }

    const withinInstallBurst = await reserveBurstSlot(database, installScope, nowMs, minIntervalMs);
    if (!withinInstallBurst) {
        const lastInstallSubmissionMs = await getLastSubmissionMs(database, installScope);
        return {
            allowed: false,
            status: 429,
            retryAfterSeconds: computeRetryAfterSeconds(
                lastInstallSubmissionMs,
                nowMs,
                minIntervalSeconds,
            ),
            error: "Please wait before submitting another report.",
        };
    }

    const withinIpDaily = await reserveScopedDailySlot(database, ipDailyScope, perIpLimit, utcDay);
    if (!withinIpDaily) {
        return {
            allowed: false,
            status: 429,
            error: "Daily report limit reached for this network.",
        };
    }

    const withinInstallDaily = await reserveScopedDailySlot(
        database,
        installScope,
        perInstallLimit,
        utcDay,
    );
    if (!withinInstallDaily) {
        return {
            allowed: false,
            status: 429,
            error: "Daily report limit reached for this installation.",
        };
    }

    const withinGlobalLimit = await reserveScopedDailySlot(
        database,
        "global",
        dailyIssueLimit,
        utcDay,
    );
    const isOverflow = !withinGlobalLimit;
    if (isOverflow && overflowIssueNumber === null) {
        await refundSenderReservations(database, {
            ipDailyScope,
            installScope,
            ipBurstScope,
            nowMs,
            utcDay,
        });
        return {
            allowed: false,
            status: 503,
            error: "daily report limit reached",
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
