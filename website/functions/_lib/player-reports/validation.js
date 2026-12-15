// Multipart parsing, attachment validation, report schema checks, and environment config
// for the player report endpoint.

const MAX_REQUEST_BYTES = 8 * 1024 * 1024;
const MAX_SCREENSHOTS = 3;
const MAX_SCREENSHOT_BYTES = 2 * 1024 * 1024;
const MAX_LOG_BYTES = 64 * 1024;
const DEFAULT_PER_INSTALL_LIMIT = 3;
const DEFAULT_PER_IP_LIMIT = 5;
const DEFAULT_MIN_INTERVAL_SECONDS = 60;
const MAX_MIN_INTERVAL_SECONDS = 86_400;
const DEFAULT_DAILY_ISSUE_LIMIT = 25;
const DEFAULT_MEDIA_BASE_URL = "https://corecritical.dev/api/player-reports/media";

export const CATEGORY_LABELS = {
    crash: "Crash or freeze",
    graphics: "Graphics",
    gameplay: "Gameplay",
    performance: "Performance",
    audio: "Audio",
    controls: "Controls",
    launcher: "Launcher",
    mods: "Mods and packs",
    suggestion: "Suggestion",
};

export const ALLOWED_LOG_NAMES = ["launcher.log", "native-stderr.txt", "native-stdout.txt"];

const VALID_SEVERITIES = new Set(["cant-play", "annoying", "cosmetic"]);
const VALID_FREQUENCIES = new Set(["always", "sometimes", "once"]);
const ALLOWED_TOP_LEVEL_KEYS = new Set([
    "format_version",
    "interview_version",
    "install_hash",
    "category",
    "title",
    "description",
    "severity",
    "frequency",
    "steps",
    "answers",
    "session",
    "crash_report_id",
    "discord",
]);
const ALLOWED_SESSION_KEYS = new Set([
    "launcher_version",
    "runtime_version",
    "os",
    "architecture",
    "settings",
    "packs",
    "logs",
]);
const ALLOWED_LOG_NAME_SET = new Set(ALLOWED_LOG_NAMES);
const SCREENSHOT_SLOTS = ["screenshot0", "screenshot1", "screenshot2"];
const SCREENSHOT_SLOT_SET = new Set(SCREENSHOT_SLOTS);
const PNG_MAGIC = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
const JPEG_MAGIC = [0xff, 0xd8, 0xff];

export class RequestError extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

function isPlainObject(value) {
    return value !== null && typeof value === "object" && !Array.isArray(value);
}

function matchesBytes(bytes, signature) {
    if (bytes.byteLength < signature.length) return false;
    for (let index = 0; index < signature.length; index++) {
        if (bytes[index] !== signature[index]) return false;
    }
    return true;
}

function detectImageType(bytes) {
    if (matchesBytes(bytes, PNG_MAGIC)) return "image/png";
    if (matchesBytes(bytes, JPEG_MAGIC)) return "image/jpeg";
    return null;
}

function normalizeMimeType(value) {
    return typeof value === "string" ? value.split(";")[0].trim().toLowerCase() : "";
}

// Reads at most maxBytes from the request stream so a missing or spoofed
// Content-Length header cannot bypass the 8 MiB payload cap.
async function readBoundedBody(request, maxBytes) {
    if (!request.body) return new Uint8Array(0);
    const reader = request.body.getReader();
    const chunks = [];
    let totalBytes = 0;
    try {
        while (true) {
            const { done, value } = await reader.read();
            if (done) break;
            totalBytes += value.byteLength;
            if (totalBytes > maxBytes) {
                await reader.cancel();
                return null;
            }
            chunks.push(value);
        }
    } finally {
        reader.releaseLock();
    }

    const combined = new Uint8Array(totalBytes);
    let offset = 0;
    for (const chunk of chunks) {
        combined.set(chunk, offset);
        offset += chunk.byteLength;
    }
    return combined;
}

// All real traffic through Cloudflare carries CF-Connecting-IP; rejecting requests
// without it prevents callers from bypassing per-IP limits.
export function extractClientIp(request) {
    const rawIp = request.headers.get("cf-connecting-ip");
    const clientIp = typeof rawIp === "string" ? rawIp.trim() : "";
    if (!clientIp) {
        throw new RequestError(400, "Missing CF-Connecting-IP header.");
    }
    return clientIp;
}

// Reject missing or oversized Content-Length before touching D1 or reading the body;
// readBoundedBody still enforces the 8 MiB cap if a client lies about Content-Length.
export function validateContentLength(request) {
    const contentLengthHeader = request.headers.get("content-length");
    if (contentLengthHeader === null || contentLengthHeader.trim() === "") {
        throw new RequestError(411, "Content-Length header is required.");
    }
    const trimmedLength = contentLengthHeader.trim();
    if (!/^\d+$/.test(trimmedLength)) {
        throw new RequestError(400, "Content-Length header must be a non-negative integer.");
    }
    const declaredLength = Number(trimmedLength);
    if (!Number.isSafeInteger(declaredLength) || declaredLength > MAX_REQUEST_BYTES) {
        throw new RequestError(413, "Player report exceeds the 8 MiB size limit.");
    }
    return declaredLength;
}

export async function parseMultipartRequest(request) {
    validateContentLength(request);

    const contentType = request.headers.get("content-type") || "";
    if (!contentType.toLowerCase().includes("multipart/form-data")) {
        throw new RequestError(400, "Request must use multipart/form-data.");
    }

    let rawBytes;
    try {
        rawBytes = await readBoundedBody(request, MAX_REQUEST_BYTES);
    } catch {
        throw new RequestError(400, "Player report request body could not be read.");
    }
    if (rawBytes === null) {
        throw new RequestError(413, "Player report exceeds the 8 MiB size limit.");
    }

    let formData;
    try {
        const reparsed = new Request(request.url, {
            method: "POST",
            headers: { "content-type": contentType },
            body: rawBytes,
        });
        formData = await reparsed.formData();
    } catch {
        throw new RequestError(400, "Request body could not be parsed as multipart/form-data.");
    }

    let reportPart = null;
    const screenshotsBySlot = new Map();
    for (const [name, value] of formData.entries()) {
        if (name === "report") {
            if (reportPart !== null) {
                throw new RequestError(400, "Multiple report parts are not allowed.");
            }
            reportPart = value;
            continue;
        }
        if (name.startsWith("screenshot")) {
            if (!SCREENSHOT_SLOT_SET.has(name)) {
                throw new RequestError(
                    400,
                    `At most ${MAX_SCREENSHOTS} screenshots are allowed (screenshot0 through screenshot2).`,
                );
            }
            if (screenshotsBySlot.has(name)) {
                throw new RequestError(400, `Duplicate multipart field: ${name}.`);
            }
            screenshotsBySlot.set(name, value);
            continue;
        }
        throw new RequestError(400, `Unexpected multipart field: ${name}.`);
    }

    if (reportPart === null) {
        throw new RequestError(400, "Missing required report part.");
    }

    const screenshots = [];
    for (const slot of SCREENSHOT_SLOTS) {
        if (!screenshotsBySlot.has(slot)) continue;
        const part = screenshotsBySlot.get(slot);
        if (typeof part === "string" || typeof part?.arrayBuffer !== "function") {
            throw new RequestError(400, `Multipart field ${slot} must be an image file.`);
        }
        const bytes = new Uint8Array(await part.arrayBuffer());
        if (bytes.byteLength === 0) {
            throw new RequestError(400, `Screenshot ${slot} is empty.`);
        }
        if (bytes.byteLength > MAX_SCREENSHOT_BYTES) {
            throw new RequestError(413, "Screenshot exceeds the 2 MiB size limit.");
        }
        const declaredType = normalizeMimeType(part.type);
        const detectedType = detectImageType(bytes);
        const allowedDeclaredType = declaredType === "image/png" || declaredType === "image/jpeg";
        if (!allowedDeclaredType || !detectedType || declaredType !== detectedType) {
            throw new RequestError(
                400,
                `Screenshot ${slot} must be a valid PNG or JPEG image matching its declared content type.`,
            );
        }
        screenshots.push({
            contentType: detectedType,
            extension: detectedType === "image/png" ? "png" : "jpg",
            bytes,
        });
    }

    let reportText;
    try {
        reportText = typeof reportPart === "string" ? reportPart : await reportPart.text();
    } catch {
        throw new RequestError(400, "The report part could not be read.");
    }

    let parsedReport;
    try {
        parsedReport = JSON.parse(reportText);
    } catch {
        throw new RequestError(400, "The report part must be valid JSON.");
    }

    return { rawReport: parsedReport, screenshots };
}

function validateOptionalShortString(value, fieldName, maxLength = 200) {
    if (value === null || value === undefined) return "";
    if (typeof value !== "string") {
        throw new RequestError(400, `Field ${fieldName} must be a string or null.`);
    }
    if (value.length > maxLength) {
        throw new RequestError(400, `Field ${fieldName} exceeds ${maxLength} characters.`);
    }
    return value;
}

function validateSession(rawSession) {
    if (rawSession === null || rawSession === undefined) return null;
    if (!isPlainObject(rawSession)) {
        throw new RequestError(400, "Field session must be an object or null.");
    }
    for (const key of Object.keys(rawSession)) {
        if (!ALLOWED_SESSION_KEYS.has(key)) {
            throw new RequestError(400, `Unknown field in session: ${key}.`);
        }
    }

    const launcherVersion = validateOptionalShortString(
        rawSession.launcher_version,
        "session.launcher_version",
        120,
    );
    const runtimeVersion = validateOptionalShortString(
        rawSession.runtime_version,
        "session.runtime_version",
        120,
    );
    const os = validateOptionalShortString(rawSession.os, "session.os", 200);
    const architecture = validateOptionalShortString(
        rawSession.architecture,
        "session.architecture",
        80,
    );

    let settings = {};
    if (rawSession.settings !== null && rawSession.settings !== undefined) {
        if (!isPlainObject(rawSession.settings)) {
            throw new RequestError(400, "Field session.settings must be an object.");
        }
        settings = rawSession.settings;
    }

    const packs = [];
    if (rawSession.packs !== null && rawSession.packs !== undefined) {
        if (!Array.isArray(rawSession.packs) || rawSession.packs.length > 128) {
            throw new RequestError(
                400,
                "Field session.packs must be an array of at most 128 packs.",
            );
        }
        for (const pack of rawSession.packs) {
            if (
                !isPlainObject(pack) ||
                typeof pack.id !== "string" ||
                pack.id.length > 120 ||
                typeof pack.version !== "string" ||
                pack.version.length > 80 ||
                typeof pack.enabled !== "boolean"
            ) {
                throw new RequestError(
                    400,
                    "Each entry in session.packs must have string id, string version, and boolean enabled.",
                );
            }
            packs.push({
                id: pack.id,
                version: pack.version,
                enabled: pack.enabled,
            });
        }
    }

    const logs = {};
    if (rawSession.logs !== null && rawSession.logs !== undefined) {
        if (!isPlainObject(rawSession.logs)) {
            throw new RequestError(400, "Field session.logs must be an object.");
        }
        const encoder = new TextEncoder();
        for (const [name, content] of Object.entries(rawSession.logs)) {
            if (!ALLOWED_LOG_NAME_SET.has(name)) {
                throw new RequestError(400, `Unknown log name in session.logs: ${name}.`);
            }
            if (typeof content !== "string") {
                throw new RequestError(400, `Log ${name} must be a string.`);
            }
            if (encoder.encode(content).byteLength > MAX_LOG_BYTES) {
                throw new RequestError(400, `Log ${name} exceeds the 64 KiB limit.`);
            }
            if (content.length > 0) logs[name] = content;
        }
    }

    return {
        launcher_version: launcherVersion,
        runtime_version: runtimeVersion,
        os,
        architecture,
        settings,
        packs,
        logs,
    };
}

export function validateReport(rawReport) {
    if (!isPlainObject(rawReport)) {
        throw new RequestError(400, "The player report must be a JSON object.");
    }
    for (const key of Object.keys(rawReport)) {
        if (!ALLOWED_TOP_LEVEL_KEYS.has(key)) {
            throw new RequestError(400, `Unknown top-level field: ${key}.`);
        }
    }

    if (rawReport.format_version !== 1) {
        throw new RequestError(400, "Field format_version must be 1.");
    }
    if (!Number.isSafeInteger(rawReport.interview_version) || rawReport.interview_version < 1) {
        throw new RequestError(400, "Field interview_version must be a positive integer.");
    }
    if (
        typeof rawReport.install_hash !== "string" ||
        !/^[0-9a-f]{64}$/.test(rawReport.install_hash)
    ) {
        throw new RequestError(400, "Field install_hash must be 64 lowercase hex characters.");
    }
    if (
        typeof rawReport.category !== "string" ||
        !Object.hasOwn(CATEGORY_LABELS, rawReport.category)
    ) {
        throw new RequestError(400, "Field category is invalid.");
    }

    if (
        typeof rawReport.title !== "string" ||
        rawReport.title.length > 100 ||
        rawReport.title.trim().length < 8
    ) {
        throw new RequestError(400, "Field title must be between 8 and 100 characters.");
    }
    if (
        typeof rawReport.description !== "string" ||
        rawReport.description.length > 4000 ||
        rawReport.description.trim().length < 20
    ) {
        throw new RequestError(400, "Field description must be between 20 and 4000 characters.");
    }

    const isSuggestion = rawReport.category === "suggestion";
    const severity = rawReport.severity ?? null;
    if (severity === null) {
        if (!isSuggestion) {
            throw new RequestError(400, "Field severity may only be null for suggestion reports.");
        }
    } else if (typeof severity !== "string" || !VALID_SEVERITIES.has(severity)) {
        throw new RequestError(400, "Field severity is invalid.");
    }

    const frequency = rawReport.frequency ?? null;
    if (frequency === null) {
        if (!isSuggestion) {
            throw new RequestError(400, "Field frequency may only be null for suggestion reports.");
        }
    } else if (typeof frequency !== "string" || !VALID_FREQUENCIES.has(frequency)) {
        throw new RequestError(400, "Field frequency is invalid.");
    }

    if (typeof rawReport.steps !== "string" || rawReport.steps.length > 4000) {
        throw new RequestError(400, "Field steps must be a string of at most 4000 characters.");
    }

    if (!isPlainObject(rawReport.answers)) {
        throw new RequestError(400, "Field answers must be an object.");
    }
    const answerEntries = Object.entries(rawReport.answers);
    if (answerEntries.length > 20) {
        throw new RequestError(400, "Field answers may contain at most 20 entries.");
    }
    const answers = {};
    for (const [questionId, answerValue] of answerEntries) {
        if (!/^[a-z][a-z0-9_]{0,31}$/.test(questionId)) {
            throw new RequestError(400, `Invalid answer key: ${questionId}.`);
        }
        if (typeof answerValue !== "string" || answerValue.length > 1000) {
            throw new RequestError(
                400,
                `Answer for ${questionId} must be a string of at most 1000 characters.`,
            );
        }
        answers[questionId] = answerValue;
    }

    const session = validateSession(rawReport.session);

    let crashReportId = null;
    if (rawReport.crash_report_id !== null && rawReport.crash_report_id !== undefined) {
        if (
            typeof rawReport.crash_report_id !== "string" ||
            !/^[a-zA-Z0-9-]{1,64}$/.test(rawReport.crash_report_id)
        ) {
            throw new RequestError(400, "Field crash_report_id is invalid.");
        }
        crashReportId = rawReport.crash_report_id;
    }

    let discord = null;
    if (rawReport.discord !== null && rawReport.discord !== undefined) {
        if (typeof rawReport.discord !== "string") {
            throw new RequestError(400, "Field discord must be a string or null.");
        }
        const normalizedDiscord = rawReport.discord.toLowerCase();
        if (!/^[a-z0-9_.]{2,32}$/.test(normalizedDiscord)) {
            throw new RequestError(
                400,
                "Field discord must be 2 to 32 characters using letters, digits, underscores, or periods.",
            );
        }
        discord = normalizedDiscord;
    }

    return {
        format_version: 1,
        interview_version: rawReport.interview_version,
        install_hash: rawReport.install_hash,
        category: rawReport.category,
        title: rawReport.title,
        description: rawReport.description,
        severity,
        frequency,
        steps: rawReport.steps,
        answers,
        session,
        crash_report_id: crashReportId,
        discord,
    };
}

function parsePositiveLimit(rawValue, defaultValue, maxValue = 1000) {
    if (rawValue === undefined || rawValue === null || String(rawValue).trim() === "") {
        return defaultValue;
    }
    const parsed = Number(rawValue);
    if (!Number.isSafeInteger(parsed) || parsed < 1 || parsed > maxValue) {
        return null;
    }
    return parsed;
}

function parseMediaBaseUrl(rawValue) {
    const candidate =
        rawValue === undefined || rawValue === null || String(rawValue).trim() === ""
            ? DEFAULT_MEDIA_BASE_URL
            : String(rawValue).trim();
    try {
        const parsed = new URL(candidate);
        if (parsed.protocol !== "https:") return null;
        return candidate.replace(/\/+$/, "");
    } catch {
        return null;
    }
}

export function validateEnvironment(env) {
    const repository = env?.PLAYER_REPORT_REPOSITORY;
    const token = env?.GITHUB_TOKEN;
    const projectId = env?.PLAYER_REPORT_PROJECT_ID?.trim();
    const statusFieldId = env?.PLAYER_REPORT_STATUS_FIELD_ID?.trim();
    const backlogOptionId = env?.PLAYER_REPORT_BACKLOG_OPTION_ID?.trim();
    // Require the secret IP HMAC salt so the endpoint fails closed rather than storing
    // raw IP addresses or falling back to an unsalted hash.
    const rawIpSalt = env?.PLAYER_REPORT_IP_SALT;
    const ipSalt = typeof rawIpSalt === "string" && rawIpSalt.trim().length > 0 ? rawIpSalt : null;
    const perInstallLimit = parsePositiveLimit(
        env?.PLAYER_REPORT_PER_INSTALL_LIMIT,
        DEFAULT_PER_INSTALL_LIMIT,
    );
    const perIpLimit = parsePositiveLimit(env?.PLAYER_REPORT_PER_IP_LIMIT, DEFAULT_PER_IP_LIMIT);
    const minIntervalSeconds = parsePositiveLimit(
        env?.PLAYER_REPORT_MIN_INTERVAL_SECONDS,
        DEFAULT_MIN_INTERVAL_SECONDS,
        MAX_MIN_INTERVAL_SECONDS,
    );
    const dailyIssueLimit = parsePositiveLimit(
        env?.PLAYER_REPORT_DAILY_ISSUE_LIMIT,
        DEFAULT_DAILY_ISSUE_LIMIT,
    );
    const mediaBaseUrl = parseMediaBaseUrl(env?.PLAYER_REPORT_MEDIA_BASE_URL);

    let overflowIssueNumber = null;
    const rawOverflow = env?.PLAYER_REPORT_OVERFLOW_ISSUE_NUMBER;
    if (rawOverflow !== undefined && rawOverflow !== null && String(rawOverflow).trim() !== "") {
        const parsedOverflow = Number(rawOverflow);
        if (!Number.isSafeInteger(parsedOverflow) || parsedOverflow < 1) {
            throw new Error("Player reporting is not configured on the server.");
        }
        overflowIssueNumber = parsedOverflow;
    }

    if (
        !repository ||
        !/^[A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+$/.test(repository) ||
        !token ||
        !projectId ||
        !statusFieldId ||
        !backlogOptionId ||
        ipSalt === null ||
        perInstallLimit === null ||
        perIpLimit === null ||
        minIntervalSeconds === null ||
        dailyIssueLimit === null ||
        mediaBaseUrl === null ||
        typeof env?.PLAYER_REPORT_MEDIA?.put !== "function" ||
        typeof env?.CRASH_REPORT_DB?.prepare !== "function"
    ) {
        throw new Error("Player reporting is not configured on the server.");
    }

    const [owner, name] = repository.split("/");
    return {
        owner,
        name,
        token,
        projectId,
        statusFieldId,
        backlogOptionId,
        ipSalt,
        perInstallLimit,
        perIpLimit,
        minIntervalSeconds,
        dailyIssueLimit,
        overflowIssueNumber,
        mediaBaseUrl,
        mediaBucket: env.PLAYER_REPORT_MEDIA,
        database: env.CRASH_REPORT_DB,
    };
}
