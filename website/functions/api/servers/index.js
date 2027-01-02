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

const REPORT_EVERY_SECONDS = 60;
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

export async function onRequestGet({ request, env }) {
    if (!env.SERVER_LIST_DB) return unavailable();
    try {
        const hosts = await hostsHeardLately(env.SERVER_LIST_DB);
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

export async function onRequestPost({ request, env }) {
    if (!env.SERVER_LIST_DB) return unavailable();
    const address = request.headers.get("cf-connecting-ip");
    // The game speaks IPv4 only, so an IPv6 address would be of no use to the players.
    if (!isIpv4(address)) return json({ error: "needs_ipv4" }, 400);
    if (isBlocked(address, env)) return json({ error: "blocked" }, 403);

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
        const outcome = await saveHost(env.SERVER_LIST_DB, announcement, connection);
        if (outcome === "saved") return json({ report_again_seconds: REPORT_EVERY_SECONDS });
        return json({ error: outcome }, 429, { "retry-after": String(REPORT_EVERY_SECONDS) });
    } catch (error) {
        console.error("Server list: saving failed:", error.message);
        return unavailable();
    }
}
