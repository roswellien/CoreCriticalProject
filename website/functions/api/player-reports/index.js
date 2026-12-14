import { json } from "../../_lib/http.js";
import {
    insertPendingPlayerReport,
    markPlayerReportFailed,
    markPlayerReportFiled,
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
    parseMultipartRequest,
    RequestError,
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

export async function onRequestPost({ request, env }) {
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

    let config;
    try {
        config = validateEnvironment(env);
    } catch (error) {
        return json({ error: error.message }, 503);
    }

    let quota;
    try {
        quota = await reservePlayerReportQuota(config.database, {
            installHash: report.install_hash,
            perInstallLimit: config.perInstallLimit,
            dailyIssueLimit: config.dailyIssueLimit,
            overflowIssueNumber: config.overflowIssueNumber,
        });
    } catch (error) {
        console.error("Player report rate-limit check failed:", error.message);
        return json({ error: "The report service database is unavailable." }, 503);
    }
    if (!quota.allowed) {
        return json({ error: quota.error }, quota.status);
    }

    const sanitizedReport = sanitizeReportForIssue(report);
    const reportId = crypto.randomUUID();
    const createdUtc = new Date().toISOString();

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
