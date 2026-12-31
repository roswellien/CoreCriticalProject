// Public and Access-protected delivery guard for the signed asset pack catalog and pack archives.
//
// Public host (core-critical-asset-catalog.jcblackwell84.workers.dev):
// - Signed catalog and other static assets come from env.ASSETS (never for /packs).
// - /packs/<release>/<file>.mw3pack is served from env.PACKS only when the exact R2 key is
//   pinned in approved-packs.json AND the stored R2 object matches the pinned byte count and
//   strong ETag on HEAD before GET (with onlyIf etagMatches and If-Range preserved).
//
// Protected host (playtest.corecritical.dev):
// - Never exposes env.ASSETS or env.PACKS directly; forwards allowed requests to the
//   Access-protected origin without touching Access tokens or following redirects.
// - Unrelated paths (installers, tools, Access endpoints, queries, etc.) pass through unchanged.
// - Under /packs/, only directory indexes, one-level release listings (index.html, packs.json,
//   SHA256SUMS.txt), exact approved pack keys, reviewed protected-only pack pins, and the two
//   existing pinned private setup objects are allowed; approved binary downloads verify
//   the actual origin ETag and byte size (200 Content-Length, 206 Content-Range total) without
//   buffering the response body.
//
// ETag and size enforce storage identity at delivery time; the launcher still verifies the
// archive's size and SHA-256 against the signed catalog before installing anything.

import approvedPacks from "./approved-packs.json" with { type: "json" };

const PROTECTED_HOST = "playtest.corecritical.dev";
// One release folder, one archive. Each part starts with a letter or digit, so "." and ".."
// can never be a whole segment, and "%" is not allowed, so encoded separators can't sneak in.
const RELEASE_SEGMENT = "[A-Za-z0-9][A-Za-z0-9._-]{0,63}";
const PACK_PATH = new RegExp(
    `^\\/packs\\/(${RELEASE_SEGMENT})\\/([A-Za-z0-9][A-Za-z0-9._-]{0,127}\\.mw3pack)$`,
);
const PROTECTED_PACK_LISTING_PATH = new RegExp(
    `^\\/packs(?:\\/(?:index\\.html|${RELEASE_SEGMENT}\\/(?:index\\.html|packs\\.json|SHA256SUMS\\.txt)?)?)?$`,
);
// These existing setup objects may pass only through the Access-protected host.
// Their immutable R2 identity is reviewed independently of the public pack allowlist.
const PROTECTED_SETUP_PINS = new Map([
    [
        "/packs/2026-10-21-r1/MechWarrior-3.iso",
        {
            size: 545073152,
            etag: "ec2785cb1646833dcc4594f365c5cf98-9",
        },
    ],
    [
        "/packs/2026-10-21-r1/mw3v12.exe",
        {
            size: 6335192,
            etag: "63bc6d69001e4ab44d8e546f6b978fa9",
        },
    ],
]);
// Protected-only pack archives that may pass only through the Access-protected host.
// Their immutable R2 identity is reviewed independently of approved-packs.json and they are
// explicitly denied on the public host even if accidentally added to approved-packs.json.
const PROTECTED_PACK_PINS = new Map([
    [
        "/packs/2026-12-31-mechs-r1/mw3-remastered-models-1.5.7.mw3pack",
        {
            size: 1824114650,
            etag: "89bd10a60b897bcd1431236e2942848f-28",
        },
    ],
]);
const NO_STORE_HEADERS = { "X-Content-Type-Options": "nosniff", "Cache-Control": "no-store" };
const CONTENT_RANGE_PATTERN = /^bytes (\d+)-(\d+)\/(\d+)$/;

function parseApprovedPacks(entries) {
    const map = new Map();
    if (!entries || typeof entries !== "object") return map;
    for (const [key, value] of Object.entries(entries)) {
        if (
            PACK_PATH.test("/" + key) &&
            !PROTECTED_PACK_PINS.has("/" + key) &&
            Array.isArray(value) &&
            value.length === 2 &&
            Number.isSafeInteger(value[0]) &&
            value[0] >= 0 &&
            typeof value[1] === "string" &&
            value[1].length > 0
        ) {
            map.set(key, { size: value[0], etag: value[1] });
        }
    }
    return map;
}

function decodePercentLayer(value) {
    try {
        return decodeURIComponent(value);
    } catch {
        // Decode valid %XX sequences individually so literal or malformed "%" escapes
        // (e.g. "100%25.zip" -> "100%.zip") cannot hide later aliases.
        return value.replace(/%([0-9A-Fa-f]{2})/g, (_, hex) =>
            String.fromCharCode(parseInt(hex, 16)),
        );
    }
}

function decodePercentLayers(value) {
    const layers = [value];
    let current = value;
    for (let i = 0; i < 3; i++) {
        const next = decodePercentLayer(current);
        if (next === current) break;
        layers.push(next);
        current = next;
    }
    return layers;
}

function inspectPath(pathname) {
    const layers = decodePercentLayers(pathname);
    let inPacksNamespace = false;
    let mentionsPackSuffix = false;
    let hasTraversalAlias = false;
    for (const layer of layers) {
        const normalized = layer.replace(/\\/g, "/");
        const lower = normalized.toLowerCase();
        if (/^\/+packs(?:\/|$)/.test(lower)) inPacksNamespace = true;
        if (lower.includes(".mw3pack")) mentionsPackSuffix = true;
        if (/(?:^|\/)\.\.?(?:\/|$)/.test(normalized)) hasTraversalAlias = true;
    }
    return { inPacksNamespace, mentionsPackSuffix, hasTraversalAlias };
}

function hasBlockedContentDisposition(headerValue) {
    if (!headerValue) return false;
    const layers = decodePercentLayers(headerValue);
    for (const layer of layers) {
        const lower = layer.toLowerCase();
        if (lower.includes(".mw3pack")) return true;
        if (lower.replace(/\\/g, "").includes(".mw3pack")) return true;
    }
    // RFC 5987 filename* values must only contain valid %HH escapes; fail closed if malformed.
    if (/filename\*\s*=\s*[^;]*%(?![0-9a-f]{2})/i.test(headerValue)) return true;
    return false;
}

async function cancelResponseBody(response) {
    if (response.body) {
        try {
            await response.body.cancel();
        } catch {
            // Ignore stream cancellation errors when rejecting an unapproved response.
        }
    }
}

async function forwardProtectedNonPack(request, originFetch) {
    const upstream = await originFetch(new Request(request, { redirect: "manual" }));
    if (upstream.status >= 300) return upstream;
    if (hasBlockedContentDisposition(upstream.headers.get("Content-Disposition"))) {
        await cancelResponseBody(upstream);
        return new Response("Pack does not match approved release", {
            status: 503,
            headers: NO_STORE_HEADERS,
        });
    }
    return upstream;
}

function matchesStrongEtag(headerValue, expectedEtag) {
    if (!headerValue) return false;
    const trimmed = headerValue.trim();
    if (trimmed.startsWith("W/") || trimmed.startsWith("w/")) return false;
    return trimmed === `"${expectedEtag}"`;
}

function verifyProtectedPackResponse(response, pin) {
    if (response.status === 200) {
        if (!matchesStrongEtag(response.headers.get("ETag"), pin.etag)) return false;
        const contentLength = response.headers.get("Content-Length");
        return (
            contentLength !== null &&
            /^\d+$/.test(contentLength) &&
            Number(contentLength) === pin.size
        );
    }
    if (response.status === 206) {
        if (!matchesStrongEtag(response.headers.get("ETag"), pin.etag)) return false;
        const match = CONTENT_RANGE_PATTERN.exec(response.headers.get("Content-Range") ?? "");
        if (!match) return false;
        const start = Number(match[1]);
        const end = Number(match[2]);
        const total = Number(match[3]);
        if (total !== pin.size || start > end || end >= total) return false;
        const contentLength = response.headers.get("Content-Length");
        if (contentLength !== null && contentLength !== String(end - start + 1)) return false;
        return true;
    }
    // Preserve Access redirects (3xx), conditional 304, and Access/origin errors (4xx/5xx).
    return response.status >= 300;
}

async function handleProtected(request, path, approved, originFetch) {
    const inspected = inspectPath(path);
    if (inspected.hasTraversalAlias) {
        return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    }

    const packMatch = PACK_PATH.exec(path);
    const setupPin = PROTECTED_SETUP_PINS.get(path);
    const protectedPackPin = PROTECTED_PACK_PINS.get(path);
    if (packMatch || setupPin) {
        const key = path.slice(1);
        const pin = setupPin ?? protectedPackPin ?? approved.get(key);
        if (!pin) return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
        if (!["GET", "HEAD"].includes(request.method)) {
            return new Response("Read-only pack delivery", {
                status: 405,
                headers: { ...NO_STORE_HEADERS, Allow: "GET, HEAD" },
            });
        }
        const upstream = await originFetch(new Request(request, { redirect: "manual" }));
        if (
            !verifyProtectedPackResponse(upstream, pin) ||
            (setupPin &&
                upstream.status < 300 &&
                hasBlockedContentDisposition(upstream.headers.get("Content-Disposition")))
        ) {
            await cancelResponseBody(upstream);
            return new Response("Pack does not match approved release", {
                status: 503,
                headers: NO_STORE_HEADERS,
            });
        }
        return upstream;
    }

    if (inspected.mentionsPackSuffix) {
        return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    }

    if (inspected.inPacksNamespace) {
        if (PROTECTED_PACK_LISTING_PATH.test(path)) {
            return forwardProtectedNonPack(request, originFetch);
        }
        return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    }

    return forwardProtectedNonPack(request, originFetch);
}

async function handlePublic(request, path, env, approved) {
    const inspected = inspectPath(path);
    if (!inspected.inPacksNamespace) return env.ASSETS.fetch(request);

    if (!["GET", "HEAD"].includes(request.method)) {
        return new Response("Read-only pack delivery", {
            status: 405,
            headers: { ...NO_STORE_HEADERS, Allow: "GET, HEAD" },
        });
    }
    const match = PACK_PATH.exec(path);
    if (!match) return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    if (PROTECTED_PACK_PINS.has(path)) {
        return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    }
    const filename = match[2];
    const key = path.slice(1);
    const pin = approved.get(key);
    if (!pin) return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });

    const info = await env.PACKS.head(key);
    if (!info) return new Response("Pack not found", { status: 404, headers: NO_STORE_HEADERS });
    const expectedHttpEtag = `"${pin.etag}"`;
    if (
        info.size !== pin.size ||
        info.etag !== pin.etag ||
        (info.httpEtag && info.httpEtag !== expectedHttpEtag)
    ) {
        return new Response("Pack does not match approved release", {
            status: 503,
            headers: NO_STORE_HEADERS,
        });
    }

    const responseHeaders = new Headers({
        ...NO_STORE_HEADERS,
        "Content-Type": "application/octet-stream",
        "Content-Disposition": 'attachment; filename="' + filename + '"',
        ETag: info.httpEtag || expectedHttpEtag,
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
    const validatorMatches = !ifRange || ifRange === expectedHttpEtag || ifRange === pin.etag;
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
    if (request.method === "HEAD") {
        return new Response(null, { status: range ? 206 : 200, headers: responseHeaders });
    }

    // Bind the body to the validator sent above, so a replaced object can't be mixed in.
    const object = await env.PACKS.get(key, {
        onlyIf: { etagMatches: pin.etag },
        ...(range ? { range } : {}),
    });
    if (!object || !("body" in object)) {
        return new Response("Pack changed; retry", { status: 503, headers: NO_STORE_HEADERS });
    }
    return new Response(object.body, { status: range ? 206 : 200, headers: responseHeaders });
}

export function createWorker(pins = approvedPacks, originFetch = fetch) {
    const approved = parseApprovedPacks(pins);
    return {
        async fetch(request, env) {
            const url = new URL(request.url);
            if (url.hostname === PROTECTED_HOST) {
                return handleProtected(request, url.pathname, approved, originFetch);
            }
            return handlePublic(request, url.pathname, env, approved);
        },
    };
}

export default createWorker();
