// Limits how many addresses one visitor can ask for. The counter lives in Cloudflare's cache:
// nothing about visitors reaches the database, and refusing costs no database write. It counts
// per data centre and two requests at once may count as one, which is good enough here: it
// makes collecting all addresses slow, and no single address is a secret.

const MOST_VISITS = 30;
const WINDOW_SECONDS = 600;

export async function mayVisit(cache, address) {
    const key = new Request(`https://server-list.invalid/visits/${address}`);
    const counter = await cache.match(key);
    const visits = counter ? Number(await counter.text()) : 0;
    if (visits >= MOST_VISITS) return false;
    const headers = { "cache-control": `max-age=${WINDOW_SECONDS}` };
    await cache.put(key, new Response(String(visits + 1), { headers }));
    return true;
}
