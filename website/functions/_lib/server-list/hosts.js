// The machines that run game servers, one database row each (migrations/server-list/).

// A machine reports every minute; it may miss one report and half of the next.
export const HEARD_WITHIN_MS = 150_000;

// Cloudflare's free plan allows 100,000 written rows a day for the whole account, and the
// crash and player reports need some of them. These limits keep the list below 85,000 for
// good: 40 machines, each with one report in 55 seconds and 500 quick ones a day.
const MAX_HOSTS = 40;
const REGULAR_AFTER_MS = 55_000;
const QUICK_REPORTS_A_DAY = 500; // after a change, such as the next map
const QUICK_AFTER_MS = 10_000;
const MAX_HOSTS_PER_ADDRESS = 4;
// A machine that stopped keeps its row this long. Otherwise a new secret would get around the
// limits above.
const DAY_MS = 24 * 60 * 60_000;

async function sha256Hex(text) {
    const digest = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(text));
    return Array.from(new Uint8Array(digest), (byte) => byte.toString(16).padStart(2, "0")).join(
        "",
    );
}

// The database holds no secrets, only what follows from them.
export function hostKeyOf(secret) {
    return sha256Hex(`host:${secret}`);
}

// Stays the same as long as the machine keeps its secret, so that it can be a favourite.
function serverIdOf(secret, serverKey) {
    return sha256Hex(`server:${secret}:${serverKey}`).then((hash) => hash.slice(0, 32));
}

// The quick reports of this day including this one, or null if it comes too soon.
function countQuickReports(known, isEmpty, now) {
    const day = Math.floor(now / DAY_MS);
    const before = known.quick_day === day ? known.quick_count : 0;
    const waited = now - known.heard_ms;
    if (waited >= REGULAR_AFTER_MS) return { day, count: before };
    // A machine that shuts down may say so right after another report.
    const isLongEnough = waited >= QUICK_AFTER_MS || (isEmpty && waited >= 0);
    return isLongEnough && before < QUICK_REPORTS_A_DAY ? { day, count: before + 1 } : null;
}

async function addHost(database, hostKey, address, now) {
    await database
        .prepare("DELETE FROM server_hosts WHERE heard_ms < ?")
        .bind(now - DAY_MS)
        .run();
    // One statement, so that several new machines at once cannot pass the limits together.
    return database
        .prepare(
            `
    INSERT INTO server_hosts (host_key, address, heard_ms, quick_day, quick_count, servers)
    SELECT ?1, ?2, 0, 0, 0, '[]'
    WHERE (SELECT COUNT(*) FROM server_hosts) < ?3
      AND (SELECT COUNT(*) FROM server_hosts WHERE address = ?2) < ?4
    ON CONFLICT(host_key) DO NOTHING
    RETURNING heard_ms, quick_day, quick_count
  `,
        )
        .bind(hostKey, address, MAX_HOSTS, MAX_HOSTS_PER_ADDRESS)
        .first();
}

// Returns "saved", "too_soon" or "full".
export async function saveHost(database, announcement, connection, now = Date.now()) {
    const hostKey = await hostKeyOf(announcement.secret);
    let known = await database
        .prepare("SELECT heard_ms, quick_day, quick_count FROM server_hosts WHERE host_key = ?")
        .bind(hostKey)
        .first();
    known ??= await addHost(database, hostKey, connection.address, now);
    if (!known) return "full";
    const quick = countQuickReports(known, announcement.servers.length === 0, now);
    if (!quick) return "too_soon";
    const servers = await Promise.all(
        announcement.servers.map(async ({ key, ...server }) => ({
            id: await serverIdOf(announcement.secret, key),
            ...server,
        })),
    );
    // Only if no other report of this machine was saved since it was read above.
    const saved = await database
        .prepare(
            `
    UPDATE server_hosts SET
      address = ?, heard_ms = ?, quick_day = ?, quick_count = ?,
      delay_ms = ?, latitude = ?, longitude = ?, servers = ?
    WHERE host_key = ? AND heard_ms = ?
    RETURNING heard_ms
  `,
        )
        .bind(
            connection.address,
            now,
            quick.day,
            quick.count,
            connection.place.delayMs,
            connection.place.latitude,
            connection.place.longitude,
            JSON.stringify(servers),
            hostKey,
            known.heard_ms,
        )
        .first();
    return saved ? "saved" : "too_soon";
}

export async function hostsHeardLately(database, now = Date.now()) {
    const { results } = await database
        .prepare("SELECT * FROM server_hosts WHERE heard_ms > ?")
        .bind(now - HEARD_WITHIN_MS)
        .all();
    return results.map((row) => ({
        address: row.address,
        place: { delayMs: row.delay_ms, latitude: row.latitude, longitude: row.longitude },
        servers: JSON.parse(row.servers),
    }));
}
