// The public list of dedicated servers.
//   GET  /api/servers  what runs now; without addresses, which [id]/address.js tells
//   POST /api/servers  a machine reports its servers; an empty list takes them off

import { json } from "../../_lib/http.js";
import {
    AnnouncementError,
    isIpv4,
    MAX_BODY_BYTES,
    readAnnouncement,
} from "../../_lib/server-list/announcement.js";
import { hostsHeardLately, saveHost } from "../../_lib/server-list/hosts.js";
import { estimatePing, placeOf } from "../../_lib/server-list/ping.js";
import { mayVisit, NEW_MACHINES, REPORTS } from "../../_lib/server-list/visit-limit.js";

const REPORT_EVERY_SECONDS = 60;
const LIST_IS_GOOD_FOR_SECONDS = 10;
const unavailable = () => json({ error: "unavailable" }, 503);

function publicServer(server, host, visitor) {
    return {
        id: server.id,
        name: server.name,
        protocol: server.protocol,
        game_version: server.game_version,
        players: server.players,
        max_players: server.max_players,
        map: server.map,
        state: server.state,
        ping_estimate_ms: estimatePing(visitor, host.place),
    };
}

// The machines with everything but their addresses. Kept in Cloudflare's cache for a moment, so
// that many visitors at once cost the database no more than one. The answers themselves cannot be
// kept, as the ping differs for each visitor.
async function hostsToShow(env) {
    const key = new Request("https://server-list.invalid/list");
    const kept = await caches.default.match(key);
    if (kept) return kept.json();
    const hosts = (await hostsHeardLately(env.SERVER_LIST_DB)).map(({ place, servers }) => ({
        place,
        servers: servers.map(({ port, local_address, ...shown }) => shown),
    }));
    const headers = { "cache-control": `max-age=${LIST_IS_GOOD_FOR_SECONDS}` };
    await caches.default.put(key, new Response(JSON.stringify(hosts), { headers }));
    return hosts;
}

export async function onRequestGet({ request, env }) {
    if (!env.SERVER_LIST_DB) return unavailable();
    try {
        const hosts = await hostsToShow(env);
        const visitor = placeOf(request);
        const servers = hosts.flatMap((host) =>
            host.servers.map((server) => publicServer(server, host, visitor)),
        );
        return json({ format: 1, servers });
    } catch (error) {
        console.error("Server list: reading failed:", error.message);
        return unavailable();
    }
}

// Reads no more than the limit, whatever the header says.
async function readLimitedText(request) {
    if (Number(request.headers.get("content-length")) > MAX_BODY_BYTES) return null;
    const reader = request.body?.getReader();
    if (!reader) return "";
    const decoder = new TextDecoder("utf-8", { fatal: true });
    let text = "";
    let size = 0;
    for (;;) {
        const { done, value } = await reader.read();
        if (done) return text + decoder.decode();
        size += value.byteLength;
        if (size > MAX_BODY_BYTES) {
            await reader.cancel();
            return null;
        }
        text += decoder.decode(value, { stream: true });
    }
}

function isBlocked(address, env) {
    const blocked = (env.SERVER_LIST_BLOCKED_ADDRESSES ?? "").split(",");
    return blocked.some((entry) => entry.trim() === address);
}

const refuse = (error) => json({ error }, 429, { "retry-after": String(REPORT_EVERY_SECONDS) });

export async function onRequestPost({ request, env }) {
    if (!env.SERVER_LIST_DB) return unavailable();
    const address = request.headers.get("cf-connecting-ip");
    // The game speaks IPv4 only, so an IPv6 address would be of no use to the players.
    if (!isIpv4(address)) return json({ error: "needs_ipv4" }, 400);
    if (isBlocked(address, env)) return json({ error: "blocked" }, 403);
    // A page on another website could otherwise let its visitors' browsers report servers.
    const type = (request.headers.get("content-type") ?? "").split(";")[0].trim().toLowerCase();
    if (type !== "application/json") return json({ error: "invalid", what: "content-type" }, 415);

    let announcement;
    try {
        const text = await readLimitedText(request);
        if (text === null) return json({ error: "too_large" }, 413);
        announcement = readAnnouncement(text);
    } catch (error) {
        const what = error instanceof AnnouncementError ? error.message : "text";
        return json({ error: "invalid", what }, 400);
    }

    try {
        const connection = { address, place: placeOf(request) };
        if (!(await mayVisit(caches.default, REPORTS, address))) return refuse("too_soon");
        const mayAdd = () => mayVisit(caches.default, NEW_MACHINES, address);
        const now = Date.now();
        const outcome = await saveHost(env.SERVER_LIST_DB, announcement, connection, now, mayAdd);
        if (outcome === "saved") return json({ report_again_seconds: REPORT_EVERY_SECONDS });
        return refuse(outcome);
    } catch (error) {
        console.error("Server list: saving failed:", error.message);
        return unavailable();
    }
}
