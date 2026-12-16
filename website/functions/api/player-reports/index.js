import { utcDayString } from "../../_lib/daily-limits.js";
import { json } from "../../_lib/http.js";
import {
    checkIpRateLimits,
    deriveBurstIpKey,
    deriveDailyIpKey,
    insertPendingPlayerReport,
    markPlayerReportFailed,
    markPlayerReportFiled,
    normalizeClientNetwork,
    reservePlayerReportQuota,
} from "../../_lib/player-reports/archive.js";
import {
    addIssueToBacklogBoard,
    createGitHubIssue,
    lookupRepositoryAndLabels,
    submitOverflowComment,
} from "../../_lib/player-reports/board.js";
import {
    buildIssueBody,
    buildIssueTitle,
    sanitizeReportForIssue,
} from "../../_lib/player-reports/issue-body.js";
import {
    extractClientIp,
    parseMultipartRequest,
    RequestError,
    validateContentLength,
    validateEnvironment,
    validateReport,
} from "../../_lib/player-reports/validation.js";

async function deleteScreenshots(mediaBucket, keys) {
    if (keys.length === 0 || typeof mediaBucket?.delete !== "function") return;
    for (const key of keys) {
        try {
            await mediaBucket.delete(key);
        } catch {
            // Best-effort cleanup so a delete failure never masks the primary error.
        }
    }
}

async function uploadScreenshots(mediaBucket, reportId, screenshots) {
    const uploadedKeys = [];
    try {
        for (let index = 0; index < screenshots.length; index++) {
            const screenshot = screenshots[index];
            const key = `player-reports/${reportId}/${index}.${screenshot.extension}`;
            await mediaBucket.put(key, screenshot.bytes, {
                httpMetadata: { contentType: screenshot.contentType },
            });
            uploadedKeys.push(key);
        }
    } catch (error) {
        await deleteScreenshots(mediaBucket, uploadedKeys);
        throw error;
    }
    return uploadedKeys;
}

async function markFailedBestEffort(database, reportId) {
    try {
        await markPlayerReportFailed(database, reportId);
    } catch (error) {
        console.error("Player report failure status update failed:", error.message);
    }
}

async function cleanupFailedSubmission(config, reportId, uploadedKeys) {
    await deleteScreenshots(config.mediaBucket, uploadedKeys);
    await markFailedBestEffort(config.database, reportId);
}

function rateLimitResponse(result) {
    const headers = result.retryAfterSeconds
        ? { "retry-after": String(result.retryAfterSeconds) }
        : {};
    return json({ error: result.error }, result.status, headers);
}

export async function onRequestPost({ request, env, now = Date.now }) {
    // Validate server configuration before inspecting headers or reading the body so
    // missing config (including PLAYER_REPORT_IP_SALT) always fails closed with 503.
    let config;
    try {
        config = validateEnvironment(env);
    } catch (error) {
        return json({ error: error.message }, 503);
    }

    let clientIp;
    try {
        clientIp = extractClientIp(request);
        if (normalizeClientNetwork(clientIp) === null) {
            throw new RequestError(400, "Invalid CF-Connecting-IP header.");
        }
        validateContentLength(request);
    } catch (error) {
        if (error instanceof RequestError) {
            return json({ error: error.message }, error.status);
        }
        return json({ error: "Player report request could not be processed." }, 400);
    }

    const readNowMs = () => (typeof now === "function" ? now() : Number(now));
    const preCheckNowMs = readNowMs();
    const preCheckUtcDay = utcDayString(new Date(preCheckNowMs));

    let preCheckDailyIpKey;
    let burstIpKey;
    try {
        preCheckDailyIpKey = await deriveDailyIpKey(config.ipSalt, preCheckUtcDay, clientIp);
        burstIpKey = await deriveBurstIpKey(config.ipSalt, clientIp);
    } catch (error) {
        console.error("Player report IP key derivation failed:", error.message);
        return json({ error: "Player reporting is temporarily unavailable." }, 503);
    }

    // Reject already-limited or bursting IPs before reading the multipart body.
    let preCheck;
    try {
        preCheck = await checkIpRateLimits(config.database, {
            dailyIpKey: preCheckDailyIpKey,
            burstIpKey,
            perIpLimit: config.perIpLimit,
            minIntervalSeconds: config.minIntervalSeconds,
            nowMs: preCheckNowMs,
            utcDay: preCheckUtcDay,
        });
    } catch (error) {
        console.error("Player report pre-body rate-limit check failed:", error.message);
        return json({ error: "The report service database is unavailable." }, 503);
    }
    if (!preCheck.allowed) {
        return rateLimitResponse(preCheck);
    }

    let rawReport;
    let screenshots;
    try {
        ({ rawReport, screenshots } = await parseMultipartRequest(request));
    } catch (error) {
        if (error instanceof RequestError) {
            return json({ error: error.message }, error.status);
        }
        return json({ error: "Player report request could not be processed." }, 400);
    }

    let report;
    try {
        report = validateReport(rawReport);
    } catch (error) {
        if (error instanceof RequestError) {
            return json({ error: error.message }, error.status);
        }
        return json({ error: "Player report format is invalid." }, 400);
    }

    // Sample the clock again after the body finishes uploading so slow uploads are
    // judged at completion time and cannot record a stale burst timestamp or carry a
    // pre-midnight day key across UTC midnight.
    const reserveNowMs = readNowMs();
    const reserveUtcDay = utcDayString(new Date(reserveNowMs));

    let reserveDailyIpKey;
    try {
        reserveDailyIpKey = await deriveDailyIpKey(config.ipSalt, reserveUtcDay, clientIp);
    } catch (error) {
        console.error("Player report IP key derivation failed:", error.message);
        return json({ error: "Player reporting is temporarily unavailable." }, 503);
    }

    let quota;
    try {
        quota = await reservePlayerReportQuota(config.database, {
            dailyIpKey: reserveDailyIpKey,
            burstIpKey,
            installHash: report.install_hash,
            perIpLimit: config.perIpLimit,
            perInstallLimit: config.perInstallLimit,
            minIntervalSeconds: config.minIntervalSeconds,
            dailyIssueLimit: config.dailyIssueLimit,
            overflowIssueNumber: config.overflowIssueNumber,
            nowMs: reserveNowMs,
            utcDay: reserveUtcDay,
        });
    } catch (error) {
        console.error("Player report rate-limit check failed:", error.message);
        return json({ error: "The report service database is unavailable." }, 503);
    }
    if (!quota.allowed) {
        return rateLimitResponse(quota);
    }

    const sanitizedReport = sanitizeReportForIssue(report);
    const reportId = crypto.randomUUID();
    const createdUtc = new Date(reserveNowMs).toISOString();

    try {
        await insertPendingPlayerReport(config.database, {
            reportId,
            createdUtc,
            installHash: report.install_hash,
            category: report.category,
            title: sanitizedReport.title,
            discord: report.discord,
            screenshotCount: screenshots.length,
        });
    } catch (error) {
        console.error("Player report archive insert failed:", error.message);
        return json({ error: "The report service database is unavailable." }, 503);
    }

    let uploadedKeys;
    try {
        uploadedKeys = await uploadScreenshots(config.mediaBucket, reportId, screenshots);
    } catch (error) {
        console.error("Player report screenshot upload failed:", error.message);
        await markFailedBestEffort(config.database, reportId);
        return json({ error: "Failed to store report screenshots." }, 502);
    }

    const issueBody = buildIssueBody({
        reportId,
        sanitizedReport,
        screenshotCount: screenshots.length,
        mediaBaseUrl: config.mediaBaseUrl,
        overflow: quota.isOverflow,
    });

    if (quota.isOverflow) {
        let overflowResult;
        try {
            overflowResult = await submitOverflowComment(config, issueBody);
        } catch (error) {
            console.error("Player report overflow submission failed:", error.message);
            await cleanupFailedSubmission(config, reportId, uploadedKeys);
            return json({ error: "Failed to submit player report to GitHub." }, 502);
        }
        if (!overflowResult.found) {
            await cleanupFailedSubmission(config, reportId, uploadedKeys);
            return json({ error: "Configured overflow issue could not be found." }, 502);
        }

        // The pending row already preserves the report and any Discord contact, so a
        // post-submission update error is logged without failing the player's request.
        try {
            await markPlayerReportFiled(config.database, {
                reportId,
                issueNumber: null,
                issueUrl: null,
                overflow: true,
                boardError: null,
            });
        } catch (error) {
            console.error("Player report archive update failed:", error.message);
        }

        return json({ report_id: reportId, issue_url: null, overflow: true });
    }

    let createdIssue;
    try {
        const { repositoryId, labelIds } = await lookupRepositoryAndLabels(config, report.category);
        const issueTitle = buildIssueTitle(sanitizedReport);
        createdIssue = await createGitHubIssue(
            config,
            repositoryId,
            issueTitle,
            issueBody,
            labelIds,
        );
    } catch (error) {
        console.error("Player report GitHub issue creation failed:", error.message);
        await cleanupFailedSubmission(config, reportId, uploadedKeys);
        return json({ error: "Failed to submit player report to GitHub." }, 502);
    }

    // Keeping the report if the project board update fails ensures players do not lose
    // their submission over a board configuration or permission error.
    let boardError = null;
    try {
        await addIssueToBacklogBoard(config, createdIssue.id);
    } catch (error) {
        boardError = String(error?.message || error).slice(0, 1000);
        console.error("Player report board update failed:", boardError);
    }

    try {
        await markPlayerReportFiled(config.database, {
            reportId,
            issueNumber: Number.isSafeInteger(createdIssue.number) ? createdIssue.number : null,
            issueUrl: createdIssue.url,
            overflow: false,
            boardError,
        });
    } catch (error) {
        console.error("Player report archive update failed:", error.message);
    }

    return json({ report_id: reportId, issue_url: createdIssue.url, overflow: false });
}
