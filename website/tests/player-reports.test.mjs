import assert from "node:assert/strict";
import { webcrypto } from "node:crypto";
import { afterEach, test } from "node:test";
import { onRequestGet as getAdminPlayerReports } from "../functions/admin/player-reports.js";
import {
    deriveBurstIpKey,
    deriveDailyIpKey,
    normalizeClientNetwork,
} from "../functions/_lib/player-reports/archive.js";
import { onRequestPost } from "../functions/api/player-reports/index.js";
import { onRequestGet as getPlayerReportMedia } from "../functions/api/player-reports/media/[[path]].js";

const originalFetch = globalThis.fetch;
globalThis.crypto ??= webcrypto;

const VALID_INSTALL_HASH = "a".repeat(64);
const DEFAULT_CLIENT_IP = "198.51.100.10";
const DEFAULT_IP_SALT = "test-player-report-ip-salt-0123456789abcdef";
const BASE_NOW_MS = Date.UTC(2026, 11, 14, 12, 0, 0);
const PNG_BYTES = new Uint8Array([
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
]);
const JPEG_BYTES = new Uint8Array([
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01,
]);

afterEach(() => {
    globalThis.fetch = originalFetch;
});

function baseReport(overrides = {}) {
    return {
        format_version: 1,
        interview_version: 1,
        install_hash: VALID_INSTALL_HASH,
        category: "graphics",
        title: "Mech textures flicker on mission 3",
        description:
            "When entering the canyon on mission 3, terrain and mech textures flicker rapidly.",
        severity: "annoying",
        frequency: "always",
        steps: "1. Launch mission 3\n2. Look toward the ridge",
        answers: { renderer_mode: "Vulkan native preview" },
        session: {
            launcher_version: "1.0.55",
            runtime_version: "mw3-re-2026.12",
            os: "Windows 11",
            architecture: "X64",
            settings: { width: 2560, height: 1440 },
            packs: [
                { id: "hd-mechs", version: "1.2.0", enabled: true },
                { id: "extra-skins", version: "0.9.0", enabled: false },
            ],
            logs: { "launcher.log": "Started launcher cleanly\n" },
        },
        crash_report_id: null,
        discord: null,
        ...overrides,
    };
}

function installHashFor(index) {
    return index.toString(16).padStart(64, "0");
}

function makeReportRequest(
    reportOverrides = {},
    screenshots = [],
    { ip = DEFAULT_CLIENT_IP, contentLength, headers = {} } = {},
) {
    const form = new FormData();
    const reportJson = JSON.stringify(baseReport(reportOverrides));
    form.append("report", reportJson);
    let estimatedBytes = new TextEncoder().encode(reportJson).byteLength + 512;
    for (let index = 0; index < screenshots.length; index++) {
        const entry = screenshots[index];
        const fieldName = entry.fieldName ?? `screenshot${index}`;
        const fileName = entry.fileName ?? `${fieldName}.png`;
        form.append(fieldName, new Blob([entry.bytes], { type: entry.type }), fileName);
        estimatedBytes += entry.bytes.byteLength + 256;
    }
    const requestHeaders = { ...headers };
    if (ip !== null) {
        requestHeaders["cf-connecting-ip"] = ip;
    }
    if (contentLength === undefined) {
        requestHeaders["content-length"] = String(estimatedBytes);
    } else if (contentLength !== null) {
        requestHeaders["content-length"] = String(contentLength);
    }
    return new Request("https://corecritical.dev/api/player-reports", {
        method: "POST",
        headers: requestHeaders,
        body: form,
    });
}

function makeThrowingBodyRequest({ ip = DEFAULT_CLIENT_IP, contentLength = "256" } = {}) {
    let bodyRead = false;
    const stream = new ReadableStream(
        {
            pull() {
                bodyRead = true;
                throw new Error("Request body should not be read.");
            },
        },
        { highWaterMark: 0 },
    );
    const headers = { "content-type": "multipart/form-data; boundary=test" };
    if (ip !== null) {
        headers["cf-connecting-ip"] = ip;
    }
    if (contentLength !== null) {
        headers["content-length"] = contentLength;
    }
    const request = new Request("https://corecritical.dev/api/player-reports", {
        method: "POST",
        headers,
        body: stream,
        duplex: "half",
    });
    return { request, wasBodyRead: () => bodyRead || request.bodyUsed };
}

async function makeGatedReportRequest(reportOverrides = {}, { ip = DEFAULT_CLIENT_IP } = {}) {
    const baseRequest = makeReportRequest(reportOverrides, [], { ip });
    const contentType = baseRequest.headers.get("content-type");
    const bodyBytes = new Uint8Array(await baseRequest.arrayBuffer());

    let releaseBody;
    const bodyGate = new Promise((resolve) => {
        releaseBody = resolve;
    });
    let onBodyReadStarted;
    const bodyReadStarted = new Promise((resolve) => {
        onBodyReadStarted = resolve;
    });

    let sent = false;
    const stream = new ReadableStream(
        {
            async pull(controller) {
                if (sent) {
                    controller.close();
                    return;
                }
                sent = true;
                onBodyReadStarted();
                await bodyGate;
                controller.enqueue(bodyBytes);
                controller.close();
            },
        },
        { highWaterMark: 0 },
    );

    const request = new Request("https://corecritical.dev/api/player-reports", {
        method: "POST",
        headers: {
            "cf-connecting-ip": ip,
            "content-type": contentType,
            "content-length": String(bodyBytes.byteLength),
        },
        body: stream,
        duplex: "half",
    });
    return { request, bodyReadStarted, releaseBody };
}

function createFakeDatabase({
    installLimitHit = false,
    globalLimitHit = false,
    failInsert = false,
    failFiledUpdate = false,
    failRefund = false,
    failPrune = false,
    beforeGlobalReserve = null,
    beforeBurstDelete = null,
} = {}) {
    const counts = new Map();
    const lastSubmissions = new Map();
    const archivedRows = [];
    const boundValues = [];

    const recordBinds = (...values) => {
        boundValues.push(...values);
    };

    const db = {
        counts,
        lastSubmissions,
        archivedRows,
        boundValues,
        prepare(query) {
            if (query.includes("INSERT INTO player_report_daily_limits")) {
                return {
                    bind: (day, scope, limit) => {
                        recordBinds(day, scope, limit);
                        return {
                            first: async () => {
                                if (scope === "global" && beforeGlobalReserve) {
                                    await beforeGlobalReserve();
                                }
                                if (scope.startsWith("install:") && installLimitHit) return null;
                                if (scope === "global" && globalLimitHit) return null;
                                const key = `${day}:${scope}`;
                                const current = counts.get(key) ?? 0;
                                if (current >= limit) return null;
                                counts.set(key, current + 1);
                                return { report_count: current + 1 };
                            },
                        };
                    },
                };
            }
            if (query.includes("UPDATE player_report_daily_limits")) {
                return {
                    bind: (day, scope) => {
                        recordBinds(day, scope);
                        return {
                            run: async () => {
                                if (failRefund) {
                                    throw new Error("D1 daily limit refund failed");
                                }
                                const key = `${day}:${scope}`;
                                const current = counts.get(key) ?? 0;
                                if (current > 0) {
                                    counts.set(key, current - 1);
                                }
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (query.includes("FROM player_report_daily_limits")) {
                return {
                    bind: (day, scope) => {
                        recordBinds(day, scope);
                        return {
                            first: async () => {
                                if (scope.startsWith("install:") && installLimitHit) {
                                    return { report_count: Number.MAX_SAFE_INTEGER };
                                }
                                if (scope === "global" && globalLimitHit) {
                                    return { report_count: Number.MAX_SAFE_INTEGER };
                                }
                                const key = `${day}:${scope}`;
                                const current = counts.get(key);
                                return current === undefined ? null : { report_count: current };
                            },
                        };
                    },
                };
            }
            if (query.includes("INSERT INTO player_report_last_submission")) {
                return {
                    bind: (scope, nowMs, cutoffMs) => {
                        recordBinds(scope, nowMs, cutoffMs);
                        return {
                            first: async () => {
                                const previous = lastSubmissions.get(scope);
                                if (previous !== undefined && previous > cutoffMs) {
                                    return null;
                                }
                                lastSubmissions.set(scope, nowMs);
                                return { last_utc_ms: nowMs };
                            },
                        };
                    },
                };
            }
            if (
                query.includes("DELETE FROM player_report_last_submission") &&
                query.includes("scope = ?")
            ) {
                return {
                    bind: (scope, expectedUtcMs) => {
                        recordBinds(scope, expectedUtcMs);
                        return {
                            run: async () => {
                                if (beforeBurstDelete) {
                                    await beforeBurstDelete(scope, expectedUtcMs);
                                }
                                if (failRefund) {
                                    throw new Error("D1 burst refund failed");
                                }
                                if (lastSubmissions.get(scope) === expectedUtcMs) {
                                    lastSubmissions.delete(scope);
                                }
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (
                query.includes("DELETE FROM player_report_last_submission") &&
                query.includes("last_utc_ms < ?")
            ) {
                return {
                    bind: (olderThanUtcMs) => {
                        recordBinds(olderThanUtcMs);
                        return {
                            run: async () => {
                                if (failPrune) {
                                    throw new Error("D1 burst prune failed");
                                }
                                for (const [scope, lastUtcMs] of lastSubmissions.entries()) {
                                    if (lastUtcMs < olderThanUtcMs) {
                                        lastSubmissions.delete(scope);
                                    }
                                }
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (query.includes("FROM player_report_last_submission")) {
                return {
                    bind: (scope) => {
                        recordBinds(scope);
                        return {
                            first: async () => {
                                const previous = lastSubmissions.get(scope);
                                return previous === undefined ? null : { last_utc_ms: previous };
                            },
                        };
                    },
                };
            }
            if (query.includes("INSERT INTO player_reports")) {
                return {
                    bind: (
                        report_id,
                        created_utc,
                        install_hash,
                        category,
                        title,
                        discord,
                        screenshot_count,
                    ) => {
                        recordBinds(
                            report_id,
                            created_utc,
                            install_hash,
                            category,
                            title,
                            discord,
                            screenshot_count,
                        );
                        return {
                            run: async () => {
                                if (failInsert) {
                                    throw new Error("D1 archive insert failed");
                                }
                                archivedRows.push({
                                    report_id,
                                    created_utc,
                                    install_hash,
                                    category,
                                    title,
                                    status: "pending",
                                    issue_number: null,
                                    issue_url: null,
                                    overflow: 0,
                                    discord,
                                    screenshot_count,
                                    board_error: null,
                                });
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (query.includes("UPDATE player_reports") && query.includes("SET status = 'filed'")) {
                return {
                    bind: (issue_number, issue_url, overflow, board_error, report_id) => {
                        recordBinds(issue_number, issue_url, overflow, board_error, report_id);
                        return {
                            run: async () => {
                                if (failFiledUpdate) {
                                    throw new Error("D1 archive update failed");
                                }
                                const row = archivedRows.find(
                                    (entry) => entry.report_id === report_id,
                                );
                                if (row) {
                                    row.status = "filed";
                                    row.issue_number = issue_number;
                                    row.issue_url = issue_url;
                                    row.overflow = overflow;
                                    row.board_error = board_error;
                                }
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (
                query.includes("UPDATE player_reports") &&
                query.includes("SET status = 'failed'")
            ) {
                return {
                    bind: (report_id) => {
                        recordBinds(report_id);
                        return {
                            run: async () => {
                                const row = archivedRows.find(
                                    (entry) => entry.report_id === report_id,
                                );
                                if (row) {
                                    row.status = "failed";
                                }
                                return { success: true };
                            },
                        };
                    },
                };
            }
            if (query.includes("FROM player_reports") && query.includes("WHERE report_id")) {
                return {
                    bind: (reportId) => {
                        recordBinds(reportId);
                        return {
                            first: async () =>
                                archivedRows.find((row) => row.report_id === reportId) ?? null,
                        };
                    },
                };
            }
            if (query.includes("FROM player_reports")) {
                return {
                    all: async () => ({ results: [...archivedRows].reverse() }),
                };
            }
            throw new Error(`Unexpected SQL query: ${query}`);
        },
    };
    return db;
}

function createFakeR2({ failDelete = false } = {}) {
    const objects = new Map();
    const putKeys = [];
    const deletedKeys = [];
    return {
        objects,
        putKeys,
        deletedKeys,
        async put(key, bytes, options = {}) {
            putKeys.push(key);
            objects.set(key, {
                body: new Uint8Array(bytes),
                httpMetadata: options.httpMetadata ?? {},
            });
        },
        async get(key) {
            return objects.get(key) ?? null;
        },
        async delete(keyOrKeys) {
            const keys = Array.isArray(keyOrKeys) ? keyOrKeys : [keyOrKeys];
            for (const key of keys) {
                deletedKeys.push(key);
                if (failDelete) {
                    throw new Error("R2 delete failed");
                }
                objects.delete(key);
            }
        },
    };
}

function createEnvironment(overrides = {}) {
    return {
        GITHUB_TOKEN: "test-token",
        PLAYER_REPORT_REPOSITORY: "roswellien/CoreCriticalProject",
        PLAYER_REPORT_PROJECT_ID: "PVT_kwHODf7y6M4BpC8L",
        PLAYER_REPORT_STATUS_FIELD_ID: "PVTSSF_lAHODf7y6M4BpC8LzhngSSM",
        PLAYER_REPORT_BACKLOG_OPTION_ID: "f75ad846",
        PLAYER_REPORT_IP_SALT: DEFAULT_IP_SALT,
        CRASH_REPORT_DB: createFakeDatabase(),
        PLAYER_REPORT_MEDIA: createFakeR2(),
        ...overrides,
    };
}

function installGitHubMock({
    missingCategoryLabel = false,
    boardError = null,
    createIssueError = null,
    overflowCommentError = null,
} = {}) {
    const requests = [];
    globalThis.fetch = async (_url, options) => {
        const parsed = JSON.parse(options.body);
        requests.push({ query: parsed.query, variables: parsed.variables, rawBody: options.body });

        if (parsed.query.includes("issue(number:")) {
            return Response.json({
                data: {
                    repository: {
                        issue: {
                            id: "I_overflow",
                            url: "https://github.com/roswellien/CoreCriticalProject/issues/999",
                            state: "OPEN",
                        },
                    },
                },
            });
        }
        if (parsed.query.includes("triage: label")) {
            return Response.json({
                data: {
                    repository: {
                        id: "R_corecritical",
                        triage: { id: "L_needs_triage" },
                        area: { id: "L_area_launcher" },
                        category: missingCategoryLabel ? null : { id: "L_report_category" },
                    },
                },
            });
        }
        if (parsed.query.includes("createIssue")) {
            if (createIssueError) {
                return Response.json({ errors: [{ message: createIssueError }] });
            }
            return Response.json({
                data: {
                    createIssue: {
                        issue: {
                            id: "I_created",
                            number: 1028,
                            url: "https://github.com/roswellien/CoreCriticalProject/issues/1028",
                            state: "OPEN",
                        },
                    },
                },
            });
        }
        if (parsed.query.includes("addProjectV2ItemById")) {
            if (boardError) {
                return Response.json({ errors: [{ message: boardError }] });
            }
            return Response.json({
                data: { addProjectV2ItemById: { item: { id: "PVTI_item1" } } },
            });
        }
        if (parsed.query.includes("updateProjectV2ItemFieldValue")) {
            return Response.json({
                data: { updateProjectV2ItemFieldValue: { projectV2Item: { id: "PVTI_item1" } } },
            });
        }
        if (parsed.query.includes("addComment")) {
            if (overflowCommentError) {
                return Response.json({ errors: [{ message: overflowCommentError }] });
            }
            return Response.json({
                data: { addComment: { commentEdge: { node: { id: "IC_overflow1" } } } },
            });
        }
        if (parsed.query.includes("updateIssue")) {
            return Response.json({
                data: { updateIssue: { issue: { id: "I_overflow", state: "OPEN" } } },
            });
        }
        throw new Error(`Unexpected GraphQL query: ${parsed.query}`);
    };
    return requests;
}

test("creates GitHub issue, adds it to Projects v2 Backlog, stores screenshots in R2, and archives in D1", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const response = await onRequestPost({
        request: makeReportRequest({}, [
            { bytes: PNG_BYTES, type: "image/png", fileName: "shot0.png" },
            { bytes: JPEG_BYTES, type: "image/jpeg", fileName: "shot1.jpg" },
        ]),
        env,
    });

    assert.equal(response.status, 200);
    const payload = await response.json();
    assert.match(
        payload.report_id,
        /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/,
    );
    assert.equal(
        payload.issue_url,
        "https://github.com/roswellien/CoreCriticalProject/issues/1028",
    );
    assert.equal(payload.overflow, false);

    assert.equal(requests.length, 4);
    const createCall = requests.find((req) => req.query.includes("createIssue"));
    assert.equal(createCall.variables.title, "Graphics: Mech textures flicker on mission 3");
    assert.deepEqual(createCall.variables.labelIds, [
        "L_needs_triage",
        "L_area_launcher",
        "L_report_category",
    ]);
    assert.ok(createCall.variables.body.includes("| Enabled packs | `1` |"));
    assert.ok(
        createCall.variables.body.includes(
            `![Screenshot 1](https://corecritical.dev/api/player-reports/media/${payload.report_id}/0)`,
        ),
    );
    assert.ok(
        createCall.variables.body.includes(
            `![Screenshot 2](https://corecritical.dev/api/player-reports/media/${payload.report_id}/1)`,
        ),
    );
    assert.ok(createCall.variables.body.includes(`Report id: ${payload.report_id}`));
    assert.ok(!createCall.variables.body.includes("Discord contact"));

    const addItemCall = requests.find((req) => req.query.includes("addProjectV2ItemById"));
    assert.deepEqual(addItemCall.variables, {
        projectId: "PVT_kwHODf7y6M4BpC8L",
        contentId: "I_created",
    });

    const updateFieldCall = requests.find((req) =>
        req.query.includes("updateProjectV2ItemFieldValue"),
    );
    assert.deepEqual(updateFieldCall.variables, {
        projectId: "PVT_kwHODf7y6M4BpC8L",
        itemId: "PVTI_item1",
        fieldId: "PVTSSF_lAHODf7y6M4BpC8LzhngSSM",
        optionId: "f75ad846",
    });

    assert.ok(env.PLAYER_REPORT_MEDIA.objects.has(`player-reports/${payload.report_id}/0.png`));
    assert.ok(env.PLAYER_REPORT_MEDIA.objects.has(`player-reports/${payload.report_id}/1.jpg`));
    assert.equal(env.CRASH_REPORT_DB.archivedRows.length, 1);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].status, "filed");
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].issue_number, 1028);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].screenshot_count, 2);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].board_error, null);
});

test("still creates the issue when a report:* label is missing in the repository", async () => {
    const requests = installGitHubMock({ missingCategoryLabel: true });
    const env = createEnvironment();
    const response = await onRequestPost({
        request: makeReportRequest({
            category: "suggestion",
            severity: null,
            frequency: null,
        }),
        env,
    });

    assert.equal(response.status, 200);
    const createCall = requests.find((req) => req.query.includes("createIssue"));
    assert.deepEqual(createCall.variables.labelIds, ["L_needs_triage", "L_area_launcher"]);
    assert.ok(createCall.variables.title.startsWith("Suggestion: "));
});

test("never sends Discord handle to GitHub but stores it lowercased in D1", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const response = await onRequestPost({
        request: makeReportRequest({ discord: "Secret_Pilot.42" }),
        env,
    });

    assert.equal(response.status, 200);
    const payload = await response.json();
    for (const req of requests) {
        assert.ok(!req.rawBody.toLowerCase().includes("secret_pilot.42"));
    }

    const createCall = requests.find((req) => req.query.includes("createIssue"));
    assert.ok(
        createCall.variables.body.includes(
            `Reporter left a Discord contact (report id ${payload.report_id}).`,
        ),
    );
    assert.equal(env.CRASH_REPORT_DB.archivedRows.length, 1);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].discord, "secret_pilot.42");
});

test("strips mentions, escapes code fences, and redacts local paths in player text and logs", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const response = await onRequestPost({
        request: makeReportRequest({
            title: "Crash near @roswellien at C:\\Users\\Jane\\mw3.exe",
            description:
                "Ping @alice and @@bob-1 but keep user@example.com and `@code`.\n```html\n<img src=x>\n```\nPath: C:\\Users\\Jane Doe\\secret\\save.dat",
            steps: "Ask @charlie to open \\\\nas01\\share\\Jane\\file.bin",
            answers: { extra_notes: "Mention @dave and ```breakout```" },
            session: {
                launcher_version: "1.0.55",
                runtime_version: "mw3-re-2026.12",
                os: "Windows 11",
                architecture: "X64",
                settings: {},
                packs: [],
                logs: {
                    "launcher.log": "Loaded C:\\Users\\Jane Doe\\AppData\\mw3.exe\n",
                },
            },
            crash_report_id: "crash-abc123",
        }),
        env,
    });

    assert.equal(response.status, 200);
    const createCall = requests.find((req) => req.query.includes("createIssue"));
    assert.ok(!createCall.variables.title.includes("@roswellien"));
    assert.ok(createCall.variables.title.includes("roswellien"));
    assert.ok(!createCall.variables.title.includes("Jane"));

    const body = createCall.variables.body;
    assert.ok(!body.includes("@alice"));
    assert.ok(!body.includes("@bob-1"));
    assert.ok(!body.includes("@charlie"));
    assert.ok(!body.includes("@dave"));
    assert.ok(body.includes("Ping alice and bob-1"));
    assert.ok(body.includes("user@example.com"));
    assert.ok(body.includes("`@code`"));
    assert.ok(body.includes("` ` `html"));
    assert.ok(body.includes("` ` `breakout` ` `"));
    assert.ok(body.includes("<local-path>"));
    assert.ok(body.includes("<network-path>"));
    assert.ok(!body.includes("Jane Doe"));
    assert.ok(!body.includes("nas01"));
    assert.ok(body.includes("Related crash report id: `crash-abc123`"));
});

test("rejects bad magic bytes, mismatched declared image types, and > 3 screenshots with 400", async () => {
    const env = createEnvironment();

    const fakePng = await onRequestPost({
        request: makeReportRequest({}, [
            {
                bytes: new TextEncoder().encode("not a real png image"),
                type: "image/png",
                fileName: "bad.png",
            },
        ]),
        env,
    });
    assert.equal(fakePng.status, 400);

    const mismatchedType = await onRequestPost({
        request: makeReportRequest({}, [
            { bytes: PNG_BYTES, type: "image/jpeg", fileName: "wrong.jpg" },
        ]),
        env,
    });
    assert.equal(mismatchedType.status, 400);

    const fourScreenshots = await onRequestPost({
        request: makeReportRequest({}, [
            { bytes: PNG_BYTES, type: "image/png", fieldName: "screenshot0" },
            { bytes: PNG_BYTES, type: "image/png", fieldName: "screenshot1" },
            { bytes: PNG_BYTES, type: "image/png", fieldName: "screenshot2" },
            { bytes: PNG_BYTES, type: "image/png", fieldName: "screenshot3" },
        ]),
        env,
    });
    assert.equal(fourScreenshots.status, 400);
});

test("rejects payloads over 8 MiB and screenshots over 2 MiB with 413", async () => {
    const env = createEnvironment();

    const oversizedHeader = await onRequestPost({
        request: new Request("https://corecritical.dev/api/player-reports", {
            method: "POST",
            headers: {
                "cf-connecting-ip": DEFAULT_CLIENT_IP,
                "content-type": "multipart/form-data; boundary=test",
                "content-length": String(8 * 1024 * 1024 + 1),
            },
            body: "",
        }),
        env,
    });
    assert.equal(oversizedHeader.status, 413);

    const hugeScreenshot = new Uint8Array(2 * 1024 * 1024 + 16);
    hugeScreenshot.set(PNG_BYTES, 0);
    const oversizedScreenshot = await onRequestPost({
        request: makeReportRequest({}, [{ bytes: hugeScreenshot, type: "image/png" }]),
        env,
    });
    assert.equal(oversizedScreenshot.status, 413);

    const overEightMiB = new Uint8Array(8 * 1024 * 1024 + 1024);
    const actualOversized = await onRequestPost({
        request: new Request("https://corecritical.dev/api/player-reports", {
            method: "POST",
            headers: {
                "cf-connecting-ip": DEFAULT_CLIENT_IP,
                "content-type": "multipart/form-data; boundary=test",
                "content-length": "1024",
            },
            body: overEightMiB,
        }),
        env,
    });
    assert.equal(actualOversized.status, 413);
});

test("rejects unknown top-level keys and invalid schema fields with 400", async () => {
    const env = createEnvironment();

    const unknownKey = await onRequestPost({
        request: makeReportRequest({ unexpected_field: true }),
        env,
    });
    assert.equal(unknownKey.status, 400);

    const nullSeverityOnBug = await onRequestPost({
        request: makeReportRequest({ category: "crash", severity: null }),
        env,
    });
    assert.equal(nullSeverityOnBug.status, 400);

    const badDiscord = await onRequestPost({
        request: makeReportRequest({ discord: "@invalid-handle!" }),
        env,
    });
    assert.equal(badDiscord.status, 400);

    const badAnswerKey = await onRequestPost({
        request: makeReportRequest({ answers: { "Bad-Key": "value" } }),
        env,
    });
    assert.equal(badAnswerKey.status, 400);

    const oversizedLog = await onRequestPost({
        request: makeReportRequest({
            session: {
                launcher_version: "1.0.55",
                runtime_version: "mw3-re",
                os: "Windows 11",
                architecture: "X64",
                settings: {},
                packs: [],
                logs: { "launcher.log": "x".repeat(64 * 1024 + 1) },
            },
        }),
        env,
    });
    assert.equal(oversizedLog.status, 400);
});

test("enforces per-install daily rate limit with 429", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment({ PLAYER_REPORT_PER_INSTALL_LIMIT: "2" });
    let nowMs = BASE_NOW_MS;

    assert.equal(
        (await onRequestPost({ request: makeReportRequest(), env, now: () => nowMs })).status,
        200,
    );
    nowMs += 61_000;
    assert.equal(
        (await onRequestPost({ request: makeReportRequest(), env, now: () => nowMs })).status,
        200,
    );

    nowMs += 61_000;
    const callsBeforeThird = requests.length;
    const third = await onRequestPost({ request: makeReportRequest(), env, now: () => nowMs });
    assert.equal(third.status, 429);
    assert.equal(third.headers.get("retry-after"), null);
    assert.equal(requests.length, callsBeforeThird);
});

test("comments on overflow issue without board calls when global limit is reached", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment({
        PLAYER_REPORT_OVERFLOW_ISSUE_NUMBER: "999",
        CRASH_REPORT_DB: createFakeDatabase({ globalLimitHit: true }),
    });

    const response = await onRequestPost({
        request: makeReportRequest({ discord: "overflow_user" }),
        env,
    });

    assert.equal(response.status, 200);
    const payload = await response.json();
    assert.equal(payload.issue_url, null);
    assert.equal(payload.overflow, true);

    assert.ok(requests.some((req) => req.query.includes("addComment")));
    assert.ok(!requests.some((req) => req.query.includes("createIssue")));
    assert.ok(!requests.some((req) => req.query.includes("addProjectV2ItemById")));
    assert.ok(!requests.some((req) => req.query.includes("updateProjectV2ItemFieldValue")));
    for (const req of requests) {
        assert.ok(!req.rawBody.includes("overflow_user"));
    }

    assert.equal(env.CRASH_REPORT_DB.archivedRows.length, 1);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].status, "filed");
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].overflow, 1);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].issue_url, null);
    assert.equal(env.CRASH_REPORT_DB.archivedRows[0].discord, "overflow_user");
});

test("returns 503 daily report limit reached without burning per-IP or per-install count when overflow issue is unset", async () => {
    globalThis.fetch = async () => {
        throw new Error("GitHub should not be contacted.");
    };
    const db = createFakeDatabase({ globalLimitHit: true });
    const env = createEnvironment({ CRASH_REPORT_DB: db });

    const response = await onRequestPost({
        request: makeReportRequest(),
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(response.status, 503);
    assert.deepEqual(await response.json(), { error: "daily report limit reached" });

    const installEntries = [...db.counts.entries()].filter(([key]) =>
        key.includes(`install:${VALID_INSTALL_HASH}`),
    );
    const ipEntries = [...db.counts.entries()].filter(([key]) => key.includes(":ip:"));
    assert.equal(installEntries.length, 0);
    assert.equal(ipEntries.length, 0);
    assert.equal(db.lastSubmissions.size, 0);

    // Also verify the real global cap path (1 report fills global limit, 2nd sender gets 503).
    installGitHubMock();
    const liveDb = createFakeDatabase();
    const liveEnv = createEnvironment({
        CRASH_REPORT_DB: liveDb,
        PLAYER_REPORT_DAILY_ISSUE_LIMIT: "1",
    });
    const first = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(1) }, [], {
            ip: "198.51.100.41",
        }),
        env: liveEnv,
        now: () => BASE_NOW_MS,
    });
    assert.equal(first.status, 200);

    const countsBeforeSecond = new Map(liveDb.counts);
    const secondInstall = installHashFor(2);
    const second = await onRequestPost({
        request: makeReportRequest({ install_hash: secondInstall }, [], { ip: "198.51.100.42" }),
        env: liveEnv,
        now: () => BASE_NOW_MS + 61_000,
    });
    assert.equal(second.status, 503);
    assert.deepEqual(await second.json(), { error: "daily report limit reached" });
    assert.deepEqual(liveDb.counts, countsBeforeSecond);
    assert.equal(liveDb.lastSubmissions.has(`install:${secondInstall}`), false);
});

test("returns 503 and makes no R2 or GitHub calls when pending archive insert fails", async () => {
    let githubCalled = false;
    globalThis.fetch = async () => {
        githubCalled = true;
        throw new Error("GitHub should not be contacted.");
    };
    const db = createFakeDatabase({ failInsert: true });
    const bucket = createFakeR2();
    const env = createEnvironment({
        CRASH_REPORT_DB: db,
        PLAYER_REPORT_MEDIA: bucket,
    });

    const originalError = console.error;
    console.error = () => {};
    let response;
    try {
        response = await onRequestPost({
            request: makeReportRequest({ discord: "contact_pilot" }, [
                { bytes: PNG_BYTES, type: "image/png", fileName: "shot0.png" },
            ]),
            env,
        });
    } finally {
        console.error = originalError;
    }

    assert.equal(response.status, 503);
    assert.equal(githubCalled, false);
    assert.equal(bucket.putKeys.length, 0);
    assert.equal(bucket.objects.size, 0);
    assert.equal(db.archivedRows.length, 0);
});

test("returns 200 and preserves pending row with Discord contact when post-filing archive update fails", async () => {
    const requests = installGitHubMock();
    const db = createFakeDatabase({ failFiledUpdate: true });
    const env = createEnvironment({ CRASH_REPORT_DB: db });

    const originalError = console.error;
    console.error = () => {};
    let response;
    try {
        response = await onRequestPost({
            request: makeReportRequest({ discord: "Durable_Pilot.7" }),
            env,
        });
    } finally {
        console.error = originalError;
    }

    assert.equal(response.status, 200);
    const payload = await response.json();
    assert.equal(
        payload.issue_url,
        "https://github.com/roswellien/CoreCriticalProject/issues/1028",
    );
    assert.ok(requests.some((req) => req.query.includes("createIssue")));
    assert.equal(db.archivedRows.length, 1);
    assert.equal(db.archivedRows[0].report_id, payload.report_id);
    assert.equal(db.archivedRows[0].status, "pending");
    assert.equal(db.archivedRows[0].discord, "durable_pilot.7");
});

test("renders summary table metadata inside inline code spans and empty values as em-dashes", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const injectedImage = "![x](https://example.com/p.png)";
    const injectedLink = "[l](https://e.com)";

    const response = await onRequestPost({
        request: makeReportRequest({
            session: {
                launcher_version: "1.0.55",
                runtime_version: "mw3-re-2026.12",
                os: `Windows 11 ${injectedImage} ${injectedLink} \`tick\` | pipe\nline2`,
                architecture: "X64",
                settings: {},
                packs: [],
                logs: {},
            },
        }),
        env,
        now: () => BASE_NOW_MS,
    });

    assert.equal(response.status, 200);
    const createCall = requests.find((req) => req.query.includes("createIssue"));
    const body = createCall.variables.body;
    assert.ok(
        body.includes(
            "| OS | `Windows 11 ![x](https://example.com/p.png) [l](https://e.com) 'tick' \\| pipe line2 (X64)` |",
        ),
    );
    const withoutCodeSpans = body.replace(/`[^`]*`/g, "");
    assert.ok(!withoutCodeSpans.includes(injectedImage));
    assert.ok(!withoutCodeSpans.includes(injectedLink));

    const suggestionResponse = await onRequestPost({
        request: makeReportRequest({
            category: "suggestion",
            severity: null,
            frequency: null,
            session: null,
        }),
        env,
        now: () => BASE_NOW_MS + 61_000,
    });
    assert.equal(suggestionResponse.status, 200);
    const suggestionCall = requests.filter((req) => req.query.includes("createIssue"))[1];
    const suggestionBody = suggestionCall.variables.body;
    assert.ok(suggestionBody.includes("| Severity | — |"));
    assert.ok(suggestionBody.includes("| Frequency | — |"));
    assert.ok(suggestionBody.includes("| Launcher / Runtime | — |"));
    assert.ok(suggestionBody.includes("| OS | — |"));
    assert.ok(suggestionBody.includes("| Enabled packs | — |"));
});

test("deletes uploaded R2 screenshots and marks D1 row failed when GitHub createIssue fails", async () => {
    installGitHubMock({ createIssueError: "GitHub upstream error" });
    const db = createFakeDatabase();
    const bucket = createFakeR2();
    const env = createEnvironment({
        CRASH_REPORT_DB: db,
        PLAYER_REPORT_MEDIA: bucket,
    });

    const originalError = console.error;
    console.error = () => {};
    let response;
    try {
        response = await onRequestPost({
            request: makeReportRequest({ discord: "failed_pilot" }, [
                { bytes: PNG_BYTES, type: "image/png", fileName: "shot0.png" },
                { bytes: JPEG_BYTES, type: "image/jpeg", fileName: "shot1.jpg" },
            ]),
            env,
        });
    } finally {
        console.error = originalError;
    }

    assert.equal(response.status, 502);
    assert.equal(bucket.putKeys.length, 2);
    assert.deepEqual(bucket.deletedKeys, bucket.putKeys);
    assert.equal(bucket.objects.size, 0);
    assert.equal(db.archivedRows.length, 1);
    assert.equal(db.archivedRows[0].status, "failed");
    assert.equal(db.archivedRows[0].discord, "failed_pilot");
});

test("deletes uploaded R2 screenshots and marks D1 row failed when overflow comment fails", async () => {
    installGitHubMock({ overflowCommentError: "Overflow comment error" });
    const db = createFakeDatabase({ globalLimitHit: true });
    const bucket = createFakeR2();
    const env = createEnvironment({
        PLAYER_REPORT_OVERFLOW_ISSUE_NUMBER: "999",
        CRASH_REPORT_DB: db,
        PLAYER_REPORT_MEDIA: bucket,
    });

    const originalError = console.error;
    console.error = () => {};
    let response;
    try {
        response = await onRequestPost({
            request: makeReportRequest({}, [
                { bytes: PNG_BYTES, type: "image/png", fileName: "shot0.png" },
            ]),
            env,
        });
    } finally {
        console.error = originalError;
    }

    assert.equal(response.status, 502);
    assert.equal(bucket.putKeys.length, 1);
    assert.deepEqual(bucket.deletedKeys, bucket.putKeys);
    assert.equal(bucket.objects.size, 0);
    assert.equal(db.archivedRows.length, 1);
    assert.equal(db.archivedRows[0].status, "failed");
});

test("still returns 200 and records board_error in D1 when the Projects v2 step fails", async () => {
    installGitHubMock({ boardError: "Resource not accessible by personal access token" });
    const env = createEnvironment();
    const originalError = console.error;
    console.error = () => {};
    let response;
    try {
        response = await onRequestPost({ request: makeReportRequest(), env });
    } finally {
        console.error = originalError;
    }

    assert.equal(response.status, 200);
    const payload = await response.json();
    assert.equal(
        payload.issue_url,
        "https://github.com/roswellien/CoreCriticalProject/issues/1028",
    );
    assert.equal(payload.overflow, false);
    assert.equal(env.CRASH_REPORT_DB.archivedRows.length, 1);
    assert.equal(
        env.CRASH_REPORT_DB.archivedRows[0].board_error,
        "Resource not accessible by personal access token",
    );
});

test("keeps issue body under 48000 characters when large logs are attached", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const bigLog = `${"log diagnostic line 1234567890\n".repeat(1800)}TAIL_MARKER\n`;
    const response = await onRequestPost({
        request: makeReportRequest({
            discord: "longlog_user",
            session: {
                launcher_version: "1.0.55",
                runtime_version: "mw3-re-2026.12",
                os: "Windows 11",
                architecture: "X64",
                settings: {},
                packs: [],
                logs: {
                    "launcher.log": bigLog,
                    "native-stderr.txt": bigLog,
                    "native-stdout.txt": bigLog,
                },
            },
        }),
        env,
    });

    assert.equal(response.status, 200);
    const payload = await response.json();
    const createCall = requests.find((req) => req.query.includes("createIssue"));
    const body = createCall.variables.body;
    assert.ok(body.length <= 48_000);
    assert.ok(body.includes(`Report id: ${payload.report_id}`));
    assert.ok(body.includes(`Reporter left a Discord contact (report id ${payload.report_id}).`));
    assert.ok(body.includes("<details>"));
    assert.ok(body.includes("TAIL_MARKER"));
});

test("media GET serves PNG and JPEG with expected headers and 404s invalid ids or missing files", async () => {
    const bucket = createFakeR2();
    const reportId = "11111111-2222-4333-8444-555555555555";
    await bucket.put(`player-reports/${reportId}/0.png`, PNG_BYTES, {
        httpMetadata: { contentType: "image/png" },
    });
    await bucket.put(`player-reports/${reportId}/1.jpg`, JPEG_BYTES, {
        httpMetadata: { contentType: "image/jpeg" },
    });
    const env = { PLAYER_REPORT_MEDIA: bucket };

    const pngResponse = await getPlayerReportMedia({
        request: new Request(`https://corecritical.dev/api/player-reports/media/${reportId}/0`),
        env,
        params: { path: [reportId, "0"] },
    });
    assert.equal(pngResponse.status, 200);
    assert.equal(pngResponse.headers.get("content-type"), "image/png");
    assert.equal(pngResponse.headers.get("cache-control"), "public, max-age=31536000, immutable");
    assert.equal(pngResponse.headers.get("x-content-type-options"), "nosniff");
    assert.deepEqual(new Uint8Array(await pngResponse.arrayBuffer()), PNG_BYTES);

    const jpgResponse = await getPlayerReportMedia({
        request: new Request(`https://corecritical.dev/api/player-reports/media/${reportId}/1`),
        env,
        params: { path: [reportId, "1"] },
    });
    assert.equal(jpgResponse.status, 200);
    assert.equal(jpgResponse.headers.get("content-type"), "image/jpeg");

    for (const [url, path] of [
        ["https://corecritical.dev/api/player-reports/media/not-a-uuid/0", ["not-a-uuid", "0"]],
        [`https://corecritical.dev/api/player-reports/media/${reportId}/3`, [reportId, "3"]],
        [`https://corecritical.dev/api/player-reports/media/${reportId}/2`, [reportId, "2"]],
        [
            `https://corecritical.dev/api/player-reports/media/${reportId}/0/extra`,
            [reportId, "0", "extra"],
        ],
    ]) {
        const notFound = await getPlayerReportMedia({
            request: new Request(url),
            env,
            params: { path },
        });
        assert.equal(notFound.status, 404, url);
    }
});

test("returns 503 when required server configuration is missing", async () => {
    globalThis.fetch = async () => {
        throw new Error("GitHub should not be contacted.");
    };

    const emptyEnv = await onRequestPost({ request: makeReportRequest(), env: {} });
    assert.equal(emptyEnv.status, 503);

    const missingProject = await onRequestPost({
        request: makeReportRequest(),
        env: createEnvironment({ PLAYER_REPORT_PROJECT_ID: "" }),
    });
    assert.equal(missingProject.status, 503);

    const missingBucket = await onRequestPost({
        request: makeReportRequest(),
        env: createEnvironment({ PLAYER_REPORT_MEDIA: null }),
    });
    assert.equal(missingBucket.status, 503);

    const missingDb = await onRequestPost({
        request: makeReportRequest(),
        env: createEnvironment({ CRASH_REPORT_DB: null }),
    });
    assert.equal(missingDb.status, 503);

    const missingSalt = await onRequestPost({
        request: makeReportRequest(),
        env: createEnvironment({ PLAYER_REPORT_IP_SALT: "" }),
    });
    assert.equal(missingSalt.status, 503);

    const unsetSalt = await onRequestPost({
        request: makeReportRequest({}, [], { ip: null }),
        env: createEnvironment({ PLAYER_REPORT_IP_SALT: undefined }),
    });
    assert.equal(unsetSalt.status, 503);
});

let adminKeyPair;
let adminJwk;
const adminIssuer = "https://corecritical.cloudflareaccess.com";
const adminAud = "crash-report-admin-audience";
const adminEmail = "admin@example.com";

function base64Url(bytes) {
    return Buffer.from(bytes).toString("base64url");
}

async function createAdminToken(email = adminEmail) {
    if (!adminKeyPair) {
        adminKeyPair = await crypto.subtle.generateKey(
            {
                name: "RSASSA-PKCS1-v1_5",
                modulusLength: 2048,
                publicExponent: new Uint8Array([1, 0, 1]),
                hash: "SHA-256",
            },
            true,
            ["sign", "verify"],
        );
        adminJwk = await crypto.subtle.exportKey("jwk", adminKeyPair.publicKey);
        Object.assign(adminJwk, { kid: "test-key", alg: "RS256", use: "sig" });
    }
    globalThis.fetch = async () => Response.json({ keys: [adminJwk] });

    const header = base64Url(JSON.stringify({ alg: "RS256", kid: "test-key" }));
    const payload = base64Url(
        JSON.stringify({
            iss: adminIssuer,
            aud: [adminAud],
            email,
            iat: Math.floor(Date.now() / 1000),
            exp: Math.floor(Date.now() / 1000) + 300,
        }),
    );
    const input = `${header}.${payload}`;
    const signature = new Uint8Array(
        await crypto.subtle.sign(
            "RSASSA-PKCS1-v1_5",
            adminKeyPair.privateKey,
            new TextEncoder().encode(input),
        ),
    );
    return `${input}.${base64Url(signature)}`;
}

test("protects admin player-reports view with Access auth and renders escaped list and detail views", async () => {
    const db = createFakeDatabase();
    const reportId = "22222222-3333-4444-8555-666666666666";
    db.archivedRows.push({
        report_id: reportId,
        created_utc: "2026-12-13T12:00:00.000Z",
        install_hash: VALID_INSTALL_HASH,
        category: "graphics",
        title: "Flicker <script>alert(1)</script>",
        issue_number: 1028,
        issue_url: "https://github.com/roswellien/CoreCriticalProject/issues/1028",
        overflow: 0,
        discord: "pilot_42",
        status: "filed",
        screenshot_count: 1,
        board_error: "Board sync failed",
    });
    const env = createEnvironment({
        CRASH_REPORT_DB: db,
        CRASH_REPORT_ACCESS_ISSUER: adminIssuer,
        CRASH_REPORT_ACCESS_AUD: adminAud,
        CRASH_REPORT_ADMIN_EMAIL: adminEmail,
    });

    const unauthenticated = await getAdminPlayerReports({
        request: new Request("https://corecritical.dev/admin/player-reports"),
        env,
    });
    assert.equal(unauthenticated.status, 401);
    assert.ok(!(await unauthenticated.text()).includes("pilot_42"));

    const token = await createAdminToken();
    const listResponse = await getAdminPlayerReports({
        request: new Request("https://corecritical.dev/admin/player-reports", {
            headers: { "cf-access-jwt-assertion": token },
        }),
        env,
    });
    assert.equal(listResponse.status, 200);
    const listHtml = await listResponse.text();
    assert.ok(listHtml.includes(reportId));
    assert.ok(listHtml.includes("pilot_42"));
    assert.ok(listHtml.includes("&lt;script&gt;alert(1)&lt;/script&gt;"));
    assert.ok(!listHtml.includes("<script>"));

    const detailResponse = await getAdminPlayerReports({
        request: new Request(`https://corecritical.dev/admin/player-reports?id=${reportId}`, {
            headers: { "cf-access-jwt-assertion": token },
        }),
        env,
    });
    assert.equal(detailResponse.status, 200);
    const detailHtml = await detailResponse.text();
    assert.ok(detailHtml.includes("Board sync failed"));
    assert.ok(detailHtml.includes(`/api/player-reports/media/${reportId}/0`));
    assert.ok(detailHtml.includes("pilot_42"));
    assert.ok(!detailHtml.includes("<script>"));

    for (const status of ["failed", "pending"]) {
        db.archivedRows[0].status = status;
        const detailResponse = await getAdminPlayerReports({
            request: new Request(`https://corecritical.dev/admin/player-reports?id=${reportId}`, {
                headers: { "cf-access-jwt-assertion": token },
            }),
            env,
        });
        assert.equal(detailResponse.status, 200);
        const detailHtml = await detailResponse.text();
        if (status === "failed") {
            assert.ok(detailHtml.includes("Not filed"));
        } else if (status === "pending") {
            assert.ok(detailHtml.includes("Pending"));
        }
        assert.ok(!detailHtml.includes("/api/player-reports/media/"));
    }
});
