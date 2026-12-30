import { json } from "../../../_lib/http.js";

const UUID_PATTERN = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i;
const INDEX_PATTERN = /^[012]$/;
const ALLOWED_CONTENT_TYPES = new Set(["image/png", "image/jpeg"]);
const MEDIA_PATH_PREFIX = "/api/player-reports/media/";

function notFoundResponse() {
    return new Response("Not found", {
        status: 404,
        headers: {
            "content-type": "text/plain; charset=utf-8",
            "x-content-type-options": "nosniff",
        },
    });
}

function extractSegments(request, params) {
    if (Array.isArray(params?.path)) {
        return params.path;
    }
    const pathname = new URL(request.url).pathname;
    if (!pathname.startsWith(MEDIA_PATH_PREFIX)) return [];
    const rest = pathname.slice(MEDIA_PATH_PREFIX.length);
    return rest.length > 0 ? rest.split("/") : [];
}

export async function onRequestGet({ request, env, params }) {
    const segments = extractSegments(request, params);
    if (segments.length !== 2) return notFoundResponse();

    const [rawReportId, index] = segments;
    if (!UUID_PATTERN.test(rawReportId) || !INDEX_PATTERN.test(index)) {
        return notFoundResponse();
    }

    if (typeof env?.PLAYER_REPORT_MEDIA?.get !== "function") {
        return json({ error: "Player report media storage is not configured." }, 503);
    }

    const reportId = rawReportId.toLowerCase();
    const candidates = [
        { key: `player-reports/${reportId}/${index}.png`, fallbackType: "image/png" },
        { key: `player-reports/${reportId}/${index}.jpg`, fallbackType: "image/jpeg" },
    ];

    for (const candidate of candidates) {
        const object = await env.PLAYER_REPORT_MEDIA.get(candidate.key);
        if (!object) continue;

        const storedType = object.httpMetadata?.contentType;
        const contentType = ALLOWED_CONTENT_TYPES.has(storedType)
            ? storedType
            : candidate.fallbackType;
        return new Response(object.body, {
            status: 200,
            headers: {
                "content-type": contentType,
                "cache-control": "public, max-age=31536000, immutable",
                "x-content-type-options": "nosniff",
            },
        });
    }

    return notFoundResponse();
}
