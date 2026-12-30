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

test("enforces per-IP daily limit even when install_hash rotates on every request", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const attackerIp = "198.51.100.99";
    let nowMs = BASE_NOW_MS;

    for (let index = 1; index <= 5; index++) {
        const response = await onRequestPost({
            request: makeReportRequest({ install_hash: installHashFor(index) }, [], {
                ip: attackerIp,
            }),
            env,
            now: () => nowMs,
        });
        assert.equal(response.status, 200, `report ${index} should succeed`);
        nowMs += 61_000;
    }

    const callsBeforeSixth = requests.length;
    const sixth = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(6) }, [], { ip: attackerIp }),
        env,
        now: () => nowMs,
    });
    assert.equal(sixth.status, 429);
    assert.equal(requests.length, callsBeforeSixth);
});

test("enforces 60s burst interval with retry-after and allows submission after interval elapses", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    let nowMs = BASE_NOW_MS;

    const first = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(1) }, [], {
            ip: "198.51.100.30",
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(first.status, 200);

    // Same IP within 60s (even with a rotated install_hash) gets 429 with retry-after.
    nowMs += 15_000;
    const callsBeforeBurst = requests.length;
    const burstByIp = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], {
            ip: "198.51.100.30",
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(burstByIp.status, 429);
    assert.equal(burstByIp.headers.get("retry-after"), "45");
    assert.equal(requests.length, callsBeforeBurst);

    // After the full 60s interval, the same IP succeeds.
    nowMs = BASE_NOW_MS + 60_000;
    const afterInterval = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], {
            ip: "198.51.100.30",
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(afterInterval.status, 200);

    // Same install_hash from a different IP within 60s also gets 429 with retry-after.
    nowMs += 20_000;
    const callsBeforeInstallBurst = requests.length;
    const burstByInstall = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], {
            ip: "198.51.100.31",
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(burstByInstall.status, 429);
    assert.equal(burstByInstall.headers.get("retry-after"), "40");
    assert.equal(requests.length, callsBeforeInstallBurst);
});

test("rejects over-limit IP and missing Content-Length without reading the request body", async () => {
    installGitHubMock();
    const env = createEnvironment({ PLAYER_REPORT_PER_IP_LIMIT: "1" });
    const clientIp = "198.51.100.55";
    let nowMs = BASE_NOW_MS;

    // Missing Content-Length is rejected before reading the body.
    const missingLengthAttempt = makeThrowingBodyRequest({ ip: clientIp, contentLength: null });
    const missingLengthResponse = await onRequestPost({
        request: missingLengthAttempt.request,
        env,
        now: () => nowMs,
    });
    assert.equal(missingLengthResponse.status, 411);
    assert.equal(missingLengthAttempt.wasBodyRead(), false);

    // Consume the IP's single daily report.
    const first = await onRequestPost({
        request: makeReportRequest({}, [], { ip: clientIp }),
        env,
        now: () => nowMs,
    });
    assert.equal(first.status, 200);

    // Daily over-limit IP gets 429 without reading the body (even after the burst interval).
    nowMs += 61_000;
    const dailyOverLimitAttempt = makeThrowingBodyRequest({ ip: clientIp });
    const dailyOverLimitResponse = await onRequestPost({
        request: dailyOverLimitAttempt.request,
        env,
        now: () => nowMs,
    });
    assert.equal(dailyOverLimitResponse.status, 429);
    assert.equal(dailyOverLimitAttempt.wasBodyRead(), false);

    // Burst-limited IP also gets 429 without reading the body.
    const burstEnv = createEnvironment({ PLAYER_REPORT_PER_IP_LIMIT: "5" });
    const burstFirst = await onRequestPost({
        request: makeReportRequest({}, [], { ip: clientIp }),
        env: burstEnv,
        now: () => BASE_NOW_MS,
    });
    assert.equal(burstFirst.status, 200);

    const burstAttempt = makeThrowingBodyRequest({ ip: clientIp });
    const burstResponse = await onRequestPost({
        request: burstAttempt.request,
        env: burstEnv,
        now: () => BASE_NOW_MS + 10_000,
    });
    assert.equal(burstResponse.status, 429);
    assert.equal(burstResponse.headers.get("retry-after"), "50");
    assert.equal(burstAttempt.wasBodyRead(), false);
});

test("rejects missing or blank CF-Connecting-IP with 400 without reading the body", async () => {
    globalThis.fetch = async () => {
        throw new Error("GitHub should not be contacted.");
    };
    const env = createEnvironment();

    const missingIpAttempt = makeThrowingBodyRequest({ ip: null });
    const missingIpResponse = await onRequestPost({
        request: missingIpAttempt.request,
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(missingIpResponse.status, 400);
    assert.equal(missingIpAttempt.wasBodyRead(), false);

    const blankIpAttempt = makeThrowingBodyRequest({ ip: "   " });
    const blankIpResponse = await onRequestPost({
        request: blankIpAttempt.request,
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(blankIpResponse.status, 400);
    assert.equal(blankIpAttempt.wasBodyRead(), false);
});

test("never stores or forwards raw IP addresses in D1 binds, GitHub requests, or R2 keys", async () => {
    const requests = installGitHubMock();
    const db = createFakeDatabase();
    const bucket = createFakeR2();
    const env = createEnvironment({
        CRASH_REPORT_DB: db,
        PLAYER_REPORT_MEDIA: bucket,
    });
    const rawIp = "203.0.113.77";

    const response = await onRequestPost({
        request: makeReportRequest(
            {},
            [{ bytes: PNG_BYTES, type: "image/png", fileName: "shot0.png" }],
            { ip: rawIp },
        ),
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(response.status, 200);

    // Confirm hashed IP scopes were actually recorded in D1.
    const ipCountKeys = [...db.counts.keys()].filter((key) => /:ip:[0-9a-f]{64}$/.test(key));
    const ipBurstKeys = [...db.lastSubmissions.keys()].filter((key) =>
        /^ip:[0-9a-f]{64}$/.test(key),
    );
    assert.equal(ipCountKeys.length, 1);
    assert.equal(ipBurstKeys.length, 1);

    assert.ok(db.boundValues.length > 0);
    for (const value of db.boundValues) {
        assert.ok(!String(value).includes(rawIp), `raw IP leaked in D1 bind: ${value}`);
    }
    for (const row of db.archivedRows) {
        assert.ok(!JSON.stringify(row).includes(rawIp));
    }
    for (const req of requests) {
        assert.ok(!req.rawBody.includes(rawIp));
    }
    assert.equal(bucket.putKeys.length, 1);
    for (const key of bucket.putKeys) {
        assert.ok(!key.includes(rawIp));
    }

    // Keys derived on different UTC days cannot be correlated.
    const dayOneKey = await deriveDailyIpKey(DEFAULT_IP_SALT, "2026-12-14", rawIp);
    const dayTwoKey = await deriveDailyIpKey(DEFAULT_IP_SALT, "2026-12-15", rawIp);
    assert.notEqual(dayOneKey, dayTwoKey);
});

test("overflow path still enforces per-IP daily and burst limits", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment({
        PLAYER_REPORT_OVERFLOW_ISSUE_NUMBER: "999",
        PLAYER_REPORT_PER_IP_LIMIT: "2",
        CRASH_REPORT_DB: createFakeDatabase({ globalLimitHit: true }),
    });
    const clientIp = "198.51.100.88";
    let nowMs = BASE_NOW_MS;

    const first = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(1) }, [], { ip: clientIp }),
        env,
        now: () => nowMs,
    });
    assert.equal(first.status, 200);
    assert.equal((await first.json()).overflow, true);

    // Burst limit still applies during overflow.
    const callsBeforeBurst = requests.length;
    const burstOverflow = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], { ip: clientIp }),
        env,
        now: () => nowMs + 10_000,
    });
    assert.equal(burstOverflow.status, 429);
    assert.equal(burstOverflow.headers.get("retry-after"), "50");
    assert.equal(requests.length, callsBeforeBurst);

    nowMs += 61_000;
    const second = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], { ip: clientIp }),
        env,
        now: () => nowMs,
    });
    assert.equal(second.status, 200);
    assert.equal((await second.json()).overflow, true);

    // Per-IP daily limit still blocks the 3rd overflow report even with a new install_hash.
    nowMs += 61_000;
    const callsBeforeThird = requests.length;
    const third = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(3) }, [], { ip: clientIp }),
        env,
        now: () => nowMs,
    });
    assert.equal(third.status, 429);
    assert.equal(requests.length, callsBeforeThird);
});

test("normalizeClientNetwork canonicalizes IPv4, IPv4-mapped IPv6, and IPv6 /64 prefixes and rejects invalid inputs", async () => {
    assert.equal(normalizeClientNetwork("198.51.100.10"), "198.51.100.10");
    assert.equal(normalizeClientNetwork("  0.0.0.0  "), "0.0.0.0");
    assert.equal(normalizeClientNetwork("255.255.255.255"), "255.255.255.255");

    // IPv4-mapped IPv6 in compressed, mixed-case, expanded, and hex forms
    assert.equal(normalizeClientNetwork("::ffff:198.51.100.10"), "198.51.100.10");
    assert.equal(normalizeClientNetwork("::FFFF:198.51.100.10"), "198.51.100.10");
    assert.equal(normalizeClientNetwork("0:0:0:0:0:ffff:198.51.100.10"), "198.51.100.10");
    assert.equal(
        normalizeClientNetwork("0000:0000:0000:0000:0000:FFFF:198.51.100.10"),
        "198.51.100.10",
    );
    assert.equal(normalizeClientNetwork("::ffff:c633:640a"), "198.51.100.10");

    // IPv6 compressed forms, mixed case, and leading zeros truncated to /64
    assert.equal(
        normalizeClientNetwork("2001:0DB8:0001:0002:ABCD:EF01:2345:6789"),
        "2001:db8:1:2::/64",
    );
    assert.equal(normalizeClientNetwork("2001:db8:1:2::1"), "2001:db8:1:2::/64");
    assert.equal(normalizeClientNetwork("2001:DB8:1:2::"), "2001:db8:1:2::/64");
    assert.equal(normalizeClientNetwork("2001:db8::1"), "2001:db8:0:0::/64");
    assert.equal(normalizeClientNetwork("2001:0db8:0000:0000:ffff::42"), "2001:db8:0:0::/64");
    assert.equal(normalizeClientNetwork("::1"), "0:0:0:0::/64");
    assert.equal(normalizeClientNetwork("::"), "0:0:0:0::/64");
    assert.equal(normalizeClientNetwork("FE80::1:2:3:4:5"), "fe80:0:0:1::/64");

    for (const invalidIp of [
        "",
        "   ",
        null,
        undefined,
        "not-an-ip",
        "198.51.100.256",
        "198.51.100.01",
        "198.51.100",
        "198.51.100.10:443",
        "2001:db8::1::2",
        "2001:db8:::1",
        ":2001:db8::1",
        "2001:db8::1:",
        "1:2:3:4:5:6:7",
        "1:2:3:4:5:6:7:8:9",
        "1:2:3:4:5:6:7::8",
        "2001:db8:1:2::/64",
        "[2001:db8:1:2::1]",
        "fe80::1%eth0",
        "::ffff:198.51.100.999",
    ]) {
        assert.equal(
            normalizeClientNetwork(invalidIp),
            null,
            `expected null for ${String(invalidIp)}`,
        );
    }

    // Invalid CF-Connecting-IP header is rejected with 400 without reading the body.
    globalThis.fetch = async () => {
        throw new Error("GitHub should not be contacted.");
    };
    const env = createEnvironment();
    for (const badHeader of [
        "not-an-ip",
        "2001:db8::1::2",
        "198.51.100.999",
        "2001:db8:1:2::/64",
    ]) {
        const attempt = makeThrowingBodyRequest({ ip: badHeader });
        const response = await onRequestPost({
            request: attempt.request,
            env,
            now: () => BASE_NOW_MS,
        });
        assert.equal(response.status, 400, badHeader);
        assert.equal(attempt.wasBodyRead(), false, badHeader);
    }
});

test("six addresses in one IPv6 /64 share one per-IP daily limit and one burst scope", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    let nowMs = BASE_NOW_MS;

    const ipv6Addresses = [
        "2001:db8:1:2::1",
        "2001:0DB8:0001:0002::2",
        "2001:db8:1:2:0:0:0:3",
        "2001:db8:1:2:abcd:ef01:2345:6789",
        "2001:db8:1:2:ffff:ffff:ffff:fffe",
        "2001:db8:1:2::9999",
    ];

    const first = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(1) }, [], {
            ip: ipv6Addresses[0],
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(first.status, 200);

    // A different address in the same /64 within 60s hits the shared IP burst scope.
    const callsBeforeBurst = requests.length;
    const burst = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(99) }, [], {
            ip: ipv6Addresses[1],
        }),
        env,
        now: () => nowMs + 10_000,
    });
    assert.equal(burst.status, 429);
    assert.equal(burst.headers.get("retry-after"), "50");
    assert.equal(requests.length, callsBeforeBurst);

    // Reports 2 through 5 from distinct addresses in the same /64 succeed after the burst interval.
    for (let index = 1; index < 5; index++) {
        nowMs += 61_000;
        const response = await onRequestPost({
            request: makeReportRequest({ install_hash: installHashFor(index + 1) }, [], {
                ip: ipv6Addresses[index],
            }),
            env,
            now: () => nowMs,
        });
        assert.equal(response.status, 200, `report ${index + 1} should succeed`);
    }

    // 6th address in the same /64 hits the shared per-IP daily limit (default 5).
    nowMs += 61_000;
    const callsBeforeSixth = requests.length;
    const sixth = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(6) }, [], {
            ip: ipv6Addresses[5],
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(sixth.status, 429);
    assert.equal(sixth.headers.get("retry-after"), null);
    assert.equal(requests.length, callsBeforeSixth);

    // A different /64 is unaffected and still succeeds.
    const otherSubnet = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(7) }, [], {
            ip: "2001:db8:1:3::1",
        }),
        env,
        now: () => nowMs,
    });
    assert.equal(otherSubnet.status, 200);
});

test("refunds sender daily counts and burst rows when a concurrent request loses the last global slot", async () => {
    installGitHubMock();

    const utcDay = new Date(BASE_NOW_MS).toISOString().slice(0, 10);
    const firstIp = "198.51.100.61";
    const secondIp = "198.51.100.62";
    const firstInstall = installHashFor(10);
    const secondInstall = installHashFor(20);

    let arrivedAtGlobal = 0;
    let releaseBarrier;
    const bothAtGlobal = new Promise((resolve) => {
        releaseBarrier = resolve;
    });
    let raceActive = false;

    const db = createFakeDatabase({
        beforeGlobalReserve: async () => {
            if (!raceActive) return;
            arrivedAtGlobal += 1;
            if (arrivedAtGlobal === 2) {
                releaseBarrier();
            }
            await bothAtGlobal;
        },
    });
    const env = createEnvironment({
        CRASH_REPORT_DB: db,
        PLAYER_REPORT_DAILY_ISSUE_LIMIT: "2",
    });

    // Seed global count = 1 with secondIp/secondInstall so only 1 global slot remains,
    // verifying refunds restore an existing count (1) as well as a zero count (0).
    const prior = await onRequestPost({
        request: makeReportRequest({ install_hash: secondInstall }, [], { ip: secondIp }),
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(prior.status, 200);

    const raceNowMs = BASE_NOW_MS + 61_000;
    const firstDailyKey = await deriveDailyIpKey(DEFAULT_IP_SALT, utcDay, firstIp);
    const firstBurstKey = await deriveBurstIpKey(DEFAULT_IP_SALT, firstIp);
    const secondDailyKey = await deriveDailyIpKey(DEFAULT_IP_SALT, utcDay, secondIp);
    const secondBurstKey = await deriveBurstIpKey(DEFAULT_IP_SALT, secondIp);

    raceActive = true;
    const [firstResponse, secondResponse] = await Promise.all([
        onRequestPost({
            request: makeReportRequest({ install_hash: firstInstall }, [], { ip: firstIp }),
            env,
            now: () => raceNowMs,
        }),
        onRequestPost({
            request: makeReportRequest({ install_hash: secondInstall }, [], { ip: secondIp }),
            env,
            now: () => raceNowMs,
        }),
    ]);
    raceActive = false;

    assert.equal(arrivedAtGlobal, 2);
    const results = [
        {
            response: firstResponse,
            dailyKey: firstDailyKey,
            burstKey: firstBurstKey,
            install: firstInstall,
            priorCount: 0,
        },
        {
            response: secondResponse,
            dailyKey: secondDailyKey,
            burstKey: secondBurstKey,
            install: secondInstall,
            priorCount: 1,
        },
    ];
    const winner = results.find((entry) => entry.response.status === 200);
    const loser = results.find((entry) => entry.response.status === 503);
    assert.ok(winner, "one racing request should win the last global slot");
    assert.ok(loser, "the other racing request should get 503");
    assert.deepEqual(await loser.response.json(), { error: "daily report limit reached" });

    assert.equal(db.counts.get(`${utcDay}:ip:${winner.dailyKey}`), winner.priorCount + 1);
    assert.equal(db.counts.get(`${utcDay}:install:${winner.install}`), winner.priorCount + 1);
    assert.equal(db.lastSubmissions.get(`ip:${winner.burstKey}`), raceNowMs);
    assert.equal(db.lastSubmissions.get(`install:${winner.install}`), raceNowMs);

    assert.equal(db.counts.get(`${utcDay}:ip:${loser.dailyKey}`) ?? 0, loser.priorCount);
    assert.equal(db.counts.get(`${utcDay}:install:${loser.install}`) ?? 0, loser.priorCount);
    assert.equal(db.lastSubmissions.has(`ip:${loser.burstKey}`), false);
    assert.equal(db.lastSubmissions.has(`install:${loser.install}`), false);

    // Refund failures are logged and never mask the 503 response.
    let failingArrived = 0;
    let releaseFailingBarrier;
    const bothAtFailingGlobal = new Promise((resolve) => {
        releaseFailingBarrier = resolve;
    });
    const failingRefundDb = createFakeDatabase({
        failRefund: true,
        beforeGlobalReserve: async () => {
            failingArrived += 1;
            if (failingArrived === 2) {
                releaseFailingBarrier();
            }
            await bothAtFailingGlobal;
        },
    });
    const failingRefundEnv = createEnvironment({
        CRASH_REPORT_DB: failingRefundDb,
        PLAYER_REPORT_DAILY_ISSUE_LIMIT: "1",
    });

    const loggedErrors = [];
    const originalError = console.error;
    console.error = (...args) => loggedErrors.push(args.join(" "));
    let failingPair;
    try {
        failingPair = await Promise.all([
            onRequestPost({
                request: makeReportRequest({ install_hash: installHashFor(31) }, [], {
                    ip: "198.51.100.63",
                }),
                env: failingRefundEnv,
                now: () => BASE_NOW_MS,
            }),
            onRequestPost({
                request: makeReportRequest({ install_hash: installHashFor(32) }, [], {
                    ip: "198.51.100.64",
                }),
                env: failingRefundEnv,
                now: () => BASE_NOW_MS,
            }),
        ]);
    } finally {
        console.error = originalError;
    }

    assert.deepEqual(
        failingPair.map((res) => res.status).sort((a, b) => a - b),
        [200, 503],
    );
    assert.equal(loggedErrors.length, 4);
    assert.ok(loggedErrors.every((line) => line.includes("Player report quota refund")));

    // Refunding a burst row matches last_utc_ms so a newer row is never deleted.
    const newerTimestamp = raceNowMs + 61_000;
    let guardedArrived = 0;
    let releaseGuardedBarrier;
    const bothAtGuardedGlobal = new Promise((resolve) => {
        releaseGuardedBarrier = resolve;
    });
    const guardedDb = createFakeDatabase({
        beforeGlobalReserve: async () => {
            guardedArrived += 1;
            if (guardedArrived === 2) {
                releaseGuardedBarrier();
            }
            await bothAtGuardedGlobal;
        },
        beforeBurstDelete: async (scope) => {
            guardedDb.lastSubmissions.set(scope, newerTimestamp);
        },
    });
    const guardedEnv = createEnvironment({
        CRASH_REPORT_DB: guardedDb,
        PLAYER_REPORT_DAILY_ISSUE_LIMIT: "1",
    });
    const [guardedFirst, guardedSecond] = await Promise.all([
        onRequestPost({
            request: makeReportRequest({ install_hash: installHashFor(41) }, [], {
                ip: "198.51.100.65",
            }),
            env: guardedEnv,
            now: () => raceNowMs,
        }),
        onRequestPost({
            request: makeReportRequest({ install_hash: installHashFor(42) }, [], {
                ip: "198.51.100.66",
            }),
            env: guardedEnv,
            now: () => raceNowMs,
        }),
    ]);
    assert.deepEqual(
        [guardedFirst.status, guardedSecond.status].sort((a, b) => a - b),
        [200, 503],
    );
    const guardedLoserIp = guardedFirst.status === 503 ? "198.51.100.65" : "198.51.100.66";
    const guardedLoserInstall =
        guardedFirst.status === 503 ? installHashFor(41) : installHashFor(42);
    const guardedLoserBurstKey = await deriveBurstIpKey(DEFAULT_IP_SALT, guardedLoserIp);
    assert.equal(guardedDb.lastSubmissions.get(`ip:${guardedLoserBurstKey}`), newerTimestamp);
    assert.equal(guardedDb.lastSubmissions.get(`install:${guardedLoserInstall}`), newerTimestamp);
});

test("judges slow uploads at body completion time and rejects two uploads finishing together from the same IP", async () => {
    const requests = installGitHubMock();
    const env = createEnvironment();
    const clientIp = "198.51.100.75";

    // Start a slow upload before a fast report completes, then finish its body 61s later.
    const slowUpload = await makeGatedReportRequest(
        { install_hash: installHashFor(1) },
        { ip: clientIp },
    );
    const slowTimestamps = [BASE_NOW_MS, BASE_NOW_MS + 61_000];
    let slowCallIndex = 0;
    const slowPromise = onRequestPost({
        request: slowUpload.request,
        env,
        now: () => {
            const value = slowTimestamps[Math.min(slowCallIndex, slowTimestamps.length - 1)];
            slowCallIndex += 1;
            return value;
        },
    });

    await slowUpload.bodyReadStarted;

    const previousReport = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], { ip: clientIp }),
        env,
        now: () => BASE_NOW_MS,
    });
    assert.equal(previousReport.status, 200);

    slowUpload.releaseBody();
    const slowResponse = await slowPromise;
    assert.equal(slowResponse.status, 200);
    assert.equal(slowCallIndex, 2);

    const burstIpKey = await deriveBurstIpKey(DEFAULT_IP_SALT, clientIp);
    assert.equal(env.CRASH_REPORT_DB.lastSubmissions.get(`ip:${burstIpKey}`), BASE_NOW_MS + 61_000);

    // A follow-up report 1s after the slow upload completes is burst-limited against the
    // completion timestamp rather than the upload start timestamp.
    const callsBeforeFollowUp = requests.length;
    const immediateFollowUp = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(3) }, [], { ip: clientIp }),
        env,
        now: () => BASE_NOW_MS + 62_000,
    });
    assert.equal(immediateFollowUp.status, 429);
    assert.equal(immediateFollowUp.headers.get("retry-after"), "59");
    assert.equal(requests.length, callsBeforeFollowUp);

    // Two uploads from the same IP that both pass the pre-body check and finish together:
    // the second hits the atomic burst reservation and gets 429.
    const concurrentEnv = createEnvironment();
    const sharedIp = "198.51.100.76";
    const uploadA = await makeGatedReportRequest(
        { install_hash: installHashFor(11) },
        { ip: sharedIp },
    );
    const uploadB = await makeGatedReportRequest(
        { install_hash: installHashFor(12) },
        { ip: sharedIp },
    );
    let callCountA = 0;
    let callCountB = 0;
    const finishNowMs = BASE_NOW_MS + 65_000;
    const promiseA = onRequestPost({
        request: uploadA.request,
        env: concurrentEnv,
        now: () => (callCountA++ === 0 ? BASE_NOW_MS : finishNowMs),
    });
    const promiseB = onRequestPost({
        request: uploadB.request,
        env: concurrentEnv,
        now: () => (callCountB++ === 0 ? BASE_NOW_MS : finishNowMs),
    });

    await Promise.all([uploadA.bodyReadStarted, uploadB.bodyReadStarted]);
    uploadA.releaseBody();
    uploadB.releaseBody();

    const [responseA, responseB] = await Promise.all([promiseA, promiseB]);
    assert.deepEqual(
        [responseA.status, responseB.status].sort((a, b) => a - b),
        [200, 429],
    );
    const rejected = responseA.status === 429 ? responseA : responseB;
    assert.equal(rejected.headers.get("retry-after"), "60");
});

test("preserves IP burst limit across UTC midnight and prunes expired burst rows", async () => {
    const requests = installGitHubMock();
    const db = createFakeDatabase();
    const env = createEnvironment({ CRASH_REPORT_DB: db });
    const clientIp = "198.51.100.80";
    const beforeMidnightMs = Date.UTC(2026, 11, 14, 23, 59, 59);
    const afterMidnightMs = Date.UTC(2026, 11, 15, 0, 0, 1);

    const first = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(1) }, [], { ip: clientIp }),
        env,
        now: () => beforeMidnightMs,
    });
    assert.equal(first.status, 200);

    // 2 seconds later on the next UTC day with a different install_hash: still burst-limited.
    const callsBeforeSecond = requests.length;
    const second = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(2) }, [], { ip: clientIp }),
        env,
        now: () => afterMidnightMs,
    });
    assert.equal(second.status, 429);
    assert.equal(second.headers.get("retry-after"), "58");
    assert.equal(requests.length, callsBeforeSecond);

    const burstIpKey = await deriveBurstIpKey(DEFAULT_IP_SALT, clientIp);
    const dayOneDailyKey = await deriveDailyIpKey(DEFAULT_IP_SALT, "2026-12-14", clientIp);
    const dayTwoDailyKey = await deriveDailyIpKey(DEFAULT_IP_SALT, "2026-12-15", clientIp);
    assert.notEqual(burstIpKey, dayOneDailyKey);
    assert.notEqual(burstIpKey, dayTwoDailyKey);
    assert.equal(db.lastSubmissions.get(`ip:${burstIpKey}`), beforeMidnightMs);
    assert.equal(db.lastSubmissions.get(`install:${installHashFor(1)}`), beforeMidnightMs);

    // Once more than 2 * interval (120s) has elapsed, a later reservation prunes the
    // expired burst rows.
    const laterMs = beforeMidnightMs + 121_000;
    const otherIp = "198.51.100.81";
    const laterReport = await onRequestPost({
        request: makeReportRequest({ install_hash: installHashFor(3) }, [], { ip: otherIp }),
        env,
        now: () => laterMs,
    });
    assert.equal(laterReport.status, 200);

    const otherBurstIpKey = await deriveBurstIpKey(DEFAULT_IP_SALT, otherIp);
    assert.equal(db.lastSubmissions.has(`ip:${burstIpKey}`), false);
    assert.equal(db.lastSubmissions.has(`install:${installHashFor(1)}`), false);
    assert.equal(db.lastSubmissions.get(`ip:${otherBurstIpKey}`), laterMs);
    assert.equal(db.lastSubmissions.get(`install:${installHashFor(3)}`), laterMs);

    // Prune failures are best-effort and do not block report submission.
    const pruneFailEnv = createEnvironment({
        CRASH_REPORT_DB: createFakeDatabase({ failPrune: true }),
    });
    const originalError = console.error;
    const pruneErrors = [];
    console.error = (...args) => pruneErrors.push(args.join(" "));
    let pruneFailResponse;
    try {
        pruneFailResponse = await onRequestPost({
            request: makeReportRequest({ install_hash: installHashFor(4) }, [], {
                ip: "198.51.100.82",
            }),
            env: pruneFailEnv,
            now: () => laterMs,
        });
    } finally {
        console.error = originalError;
    }
    assert.equal(pruneFailResponse.status, 200);
    assert.equal(pruneErrors.length, 1);
    assert.ok(pruneErrors[0].includes("Player report burst-row prune failed"));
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
