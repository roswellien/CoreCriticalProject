// Public delivery for the signed asset pack catalog and the pack archives it points to.
//
// The signed catalog is a static asset (assets/channels/<channel>/catalog.json). Pack archives
// stay in the R2 bucket and are served from /packs/<release>/<file>.mw3pack. Owner decision
// 2026-12-05 (issue #852): every .mw3pack under packs/ may be public; nothing else in the bucket
// may be reachable, so the path must match PACK_PATH exactly and no query or header can name a key.
//
// The launcher trusts the archive only after checking its size and SHA-256 against the signed
// catalog, so this Worker's job is plain, resumable delivery: strong ETag, single open-ended
// Range ("bytes=N-") with If-Range, and HEAD. It mirrors tools/update-service/worker.mjs.

// One release folder, one archive. Each part starts with a letter or digit, so "." and ".."
// can never be a whole segment, and "%" is not allowed, so encoded separators can't sneak in.
const PACK_PATH =
    /^\/packs\/([A-Za-z0-9][A-Za-z0-9._-]{0,63})\/([A-Za-z0-9][A-Za-z0-9._-]{0,127}\.mw3pack)$/;

export default {
    async fetch(request, env) {
        const path = new URL(request.url).pathname;
        // The bare folder is handled here too, so it never reaches static assets.
        const packRoute = path === "/packs" || path.startsWith("/packs/");
        if (!packRoute) return env.ASSETS.fetch(request);

        const headers = { "X-Content-Type-Options": "nosniff", "Cache-Control": "no-store" };
        if (!["GET", "HEAD"].includes(request.method))
            return new Response("Read-only pack delivery", {
                status: 405,
                headers: { ...headers, Allow: "GET, HEAD" },
            });
        const match = PACK_PATH.exec(path);
        if (!match) return new Response("Pack not found", { status: 404, headers });
        const filename = match[2];
        const key = path.slice(1);

        const info = await env.PACKS.head(key);
        if (!info) return new Response("Pack not found", { status: 404, headers });

        const responseHeaders = new Headers({
            ...headers,
            "Content-Type": "application/octet-stream",
            "Content-Disposition": 'attachment; filename="' + filename + '"',
            ETag: info.httpEtag,
            "Accept-Ranges": "bytes",
            // Published archives are immutable: a new pack version always gets a new path.
            "Cache-Control": "public, max-age=31536000, immutable",
        });

        let range;
        const requestedRange = request.headers.get("Range");
        const ifRange = request.headers.get("If-Range");
        // A changed object (If-Range mismatch) gets the whole body, so a stale partial file
        // restarts instead of being stitched to different bytes. Only the open-ended form the
        // launcher sends ("bytes=N-") is honoured; any other Range is ignored and the whole body
        // is sent (RFC 9110 allows that), so browsers and download managers still work.
        const rangeMatch = requestedRange ? /^bytes=(\d+)-$/.exec(requestedRange) : null;
        // Accept the quoted header form we send and the bare form R2 reports. A weak validator
        // (W/"...") never matches: If-Range needs a strong comparison (RFC 9110).
        const validatorMatches = !ifRange || ifRange === info.httpEtag || ifRange === info.etag;
        if (rangeMatch && validatorMatches) {
            const offset = Number(rangeMatch[1]);
            if (!Number.isSafeInteger(offset) || offset >= info.size) {
                responseHeaders.set("Content-Range", `bytes */${info.size}`);
                responseHeaders.set("Cache-Control", "no-store");
                return new Response(null, { status: 416, headers: responseHeaders });
            }
            range = { offset, length: info.size - offset };
            responseHeaders.set("Content-Range", `bytes ${offset}-${info.size - 1}/${info.size}`);
        }
        responseHeaders.set("Content-Length", String(range?.length ?? info.size));
        if (request.method === "HEAD")
            return new Response(null, { status: range ? 206 : 200, headers: responseHeaders });

        // Bind the body to the validator sent above, so a replaced object can't be mixed in.
        const object = await env.PACKS.get(key, {
            onlyIf: { etagMatches: info.etag },
            ...(range ? { range } : {}),
        });
        if (!object || !("body" in object))
            return new Response("Pack changed; retry", { status: 503, headers });
        return new Response(object.body, { status: range ? 206 : 200, headers: responseHeaders });
    },
};
