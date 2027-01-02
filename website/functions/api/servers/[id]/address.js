// POST /api/servers/ID/address: where one server is, for a player who selected it. Not GET,
// so that no cache or history keeps it.

import { json } from "../../../_lib/http.js";
import { hostsHeardLately } from "../../../_lib/server-list/hosts.js";
import { ADDRESS_LOOKUPS, mayVisit } from "../../../_lib/server-list/visit-limit.js";

export async function onRequestPost({ request, env, params }) {
    if (!env.SERVER_LIST_DB) return json({ error: "unavailable" }, 503);
    if (!/^[0-9a-f]{32}$/.test(params.id)) return json({ error: "unknown" }, 404);
    const visitor = request.headers.get("cf-connecting-ip") ?? "";
    try {
        if (!(await mayVisit(caches.default, ADDRESS_LOOKUPS, visitor)))
            return json({ error: "too_many" }, 429);
        for (const host of await hostsHeardLately(env.SERVER_LIST_DB)) {
            const server = host.servers.find((one) => one.id === params.id);
            if (!server) continue;
            // Most routers do not let a home network reach itself by its public address. So
            // whoever comes from that same network gets the address inside it.
            const isSameNetwork = visitor === host.address && server.local_address !== null;
            const address = isSameNetwork ? server.local_address : host.address;
            return json({ address, port: server.port });
        }
        return json({ error: "unknown" }, 404);
    } catch (error) {
        console.error("Server list: looking up failed:", error.message);
        return json({ error: "unavailable" }, 503);
    }
}
