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
const MAX_SERVERS_PER_ADDRESS = 16; // of all its machines together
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
    const isLongEnough = waited >= QUICK_AFTER_MS || (isEmpty && waited > 0);
    return isLongEnough && before < QUICK_REPORTS_A_DAY ? { day, count: before + 1 } : null;
}

// Each statement below checks the limits by itself, so that several reports at once cannot pass
// them together. This part needs the values of rowValues().
const HAS_ROOM_AT_ADDRESS = `
  (SELECT COUNT(*) FROM server_hosts
    WHERE address = ?2 AND host_key <> ?1) < ${MAX_HOSTS_PER_ADDRESS}
  AND (SELECT COALESCE(SUM(json_array_length(servers)), 0) FROM server_hosts
    WHERE address = ?2 AND host_key <> ?1 AND heard_ms > ?3 - ${HEARD_WITHIN_MS})
    + json_array_length(?8) <= ${MAX_SERVERS_PER_ADDRESS}`;

// The values ?1 to ?9 of both statements.
function rowValues(hostKey, connection, now, quick, servers) {
    const { delayMs, latitude, longitude } = connection.place;
    const { address } = connection;
    return [hostKey, address, now, quick.day, delayMs, latitude, longitude, servers, quick.count];
}

function forgetOldHosts(database, now) {
    return database
        .prepare("DELETE FROM server_hosts WHERE heard_ms < ?")
        .bind(now - DAY_MS)
        .run();
}

const findHost = (database, hostKey) =>
    database
        .prepare(
            "SELECT address, heard_ms, quick_day, quick_count FROM server_hosts WHERE host_key = ?",
        )
        .bind(hostKey)
        .first();

async function addHost(database, hostKey, connection, now, servers) {
    await forgetOldHosts(database, now);
    const quick = { day: Math.floor(now / DAY_MS), count: 0 };
    const added = await database
        .prepare(
            `
    INSERT INTO server_hosts (host_key, address, heard_ms, quick_day, delay_ms, latitude,
      longitude, servers, quick_count)
    SELECT ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9
    WHERE (SELECT COUNT(*) FROM server_hosts) < ${MAX_HOSTS} AND ${HAS_ROOM_AT_ADDRESS}
    ON CONFLICT(host_key) DO NOTHING
    RETURNING heard_ms
  `,
        )
        .bind(...rowValues(hostKey, connection, now, quick, servers))
        .first();
    if (added) return "saved";
    // Another first report of this machine may have been faster.
    return (await findHost(database, hostKey)) ? "too_soon" : "full";
}

async function updateHost(database, hostKey, known, connection, now, servers, isEmpty) {
    const quick = countQuickReports(known, isEmpty, now);
    if (!quick) return "too_soon";
    // Only if no other report of this machine was saved since it was read.
    const saved = await database
        .prepare(
            `
    UPDATE server_hosts SET
      address = ?2, heard_ms = ?3, quick_day = ?4, delay_ms = ?5, latitude = ?6,
      longitude = ?7, servers = ?8, quick_count = ?9
    WHERE host_key = ?1 AND heard_ms = ?10 AND ${HAS_ROOM_AT_ADDRESS}
    RETURNING heard_ms
  `,
        )
        .bind(...rowValues(hostKey, connection, now, quick, servers), known.heard_ms)
        .first();
    if (saved) {
        // Once a day for each machine, as new machines alone may not come often enough. Only now,
        // because the row of this one may have been old as well.
        if (quick.day !== known.quick_day) await forgetOldHosts(database, now);
        return "saved";
    }
    const current = await findHost(database, hostKey);
    return current?.heard_ms === known.heard_ms ? "full" : "too_soon";
}

// Returns "saved", "too_soon" or "full". mayAdd is asked before a new machine gets a row; its
// refusal gives "too_soon".
export async function saveHost(
    database,
    announcement,
    connection,
    now = Date.now(),
    mayAdd = async () => true,
) {
    const hostKey = await hostKeyOf(announcement.secret);
    const servers = await Promise.all(
        announcement.servers.map(async ({ key, ...server }) => ({
            id: await serverIdOf(announcement.secret, key),
            ...server,
        })),
    );
    const text = JSON.stringify(servers);
    const known = await findHost(database, hostKey);
    if (known) {
        const isEmpty = servers.length === 0;
        return updateHost(database, hostKey, known, connection, now, text, isEmpty);
    }
    if (!(await mayAdd())) return "too_soon";
    return addHost(database, hostKey, connection, now, text);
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
