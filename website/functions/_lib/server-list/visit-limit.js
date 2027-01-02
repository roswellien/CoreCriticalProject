// Limits how often one visitor can ask for something. The counters live in Cloudflare's cache:
// nothing about visitors reaches the database, and refusing costs no database access. They count
// per data centre and two requests at once may count as one, which is good enough here.

import { normalizeClientNetwork } from "../player-reports/archive.js";

const WINDOW_SECONDS = 600;

// Looking up addresses: slow enough that nobody collects them all quickly. No single address is
// a secret.
export const ADDRESS_LOOKUPS = { name: "visits", most: 30 };
// All reports of one address. Four machines send about 40 in that time, and more if much changes.
export const REPORTS = { name: "reports", most: 120 };
// New machines in the list. Each try reads the whole table, and the free plan limits that.
export const NEW_MACHINES = { name: "machines", most: 20 };

export async function mayVisit(cache, limit, address, now = Date.now()) {
    // One IPv6 connection has a whole network of addresses to choose from.
    const network = encodeURIComponent(normalizeClientNetwork(address) ?? "unknown");
    // Part of the name, so that a steady visitor gets a new counter too.
    const window = Math.floor(now / (WINDOW_SECONDS * 1000));
    const key = new Request(`https://server-list.invalid/${limit.name}/${window}/${network}`);
    const counter = await cache.match(key);
    const visits = counter ? Number(await counter.text()) : 0;
    if (visits >= limit.most) return false;
    const headers = { "cache-control": `max-age=${WINDOW_SECONDS}` };
    await cache.put(key, new Response(String(visits + 1), { headers }));
    return true;
}
