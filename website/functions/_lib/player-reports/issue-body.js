// Sanitizes player-supplied report fields and builds bounded GitHub issue titles and bodies.

import { redactPaths } from "../path-redaction.js";
import { ALLOWED_LOG_NAMES, CATEGORY_LABELS } from "./validation.js";

const MAX_ISSUE_BODY_CHARS = 48_000;
const MAX_TITLE_CHARS = 120;

// Removes @mentions (including repeated @@mentions) so player text cannot ping GitHub users.
function stripMentions(text) {
    let current = text;
    while (true) {
        const next = current.replace(/(^|[^\w`])@([A-Za-z0-9-]+)/g, "$1$2");
        if (next === current) return current;
        current = next;
    }
}

function sanitizePlayerText(text) {
    return stripMentions(redactPaths(text));
}

function sanitizeTitleText(text) {
    return sanitizePlayerText(text)
        .replace(/[\r\n\t]+/g, " ")
        .trim();
}

// Wraps every non-empty table value in an inline code span so player-supplied metadata
// (such as OS or version strings) cannot render Markdown links, images, or HTML.
function escapeTableCell(value) {
    if (value === null || value === undefined) return "—";
    const collapsed = sanitizePlayerText(String(value)).replace(/\s+/g, " ").trim();
    if (collapsed.length === 0) return "—";
    const escaped = collapsed.replace(/`/g, "'").replace(/\|/g, "\\|");
    return `\`${escaped}\``;
}

function renderFencedText(text) {
    const escaped = text.replace(/```/g, "` ` `").trimEnd();
    return `\`\`\`text\n${escaped}\n\`\`\``;
}

function tailLines(text, maxChars) {
    if (maxChars <= 0) return "";
    if (text.length <= maxChars) return text;
    const tail = text.slice(-maxChars);
    const firstNewline = tail.indexOf("\n");
    return firstNewline >= 0 ? tail.slice(firstNewline + 1) : tail;
}

function trimLogForBody(content, maxChars) {
    const escaped = content.replace(/```/g, "` ` `");
    if (escaped.length <= maxChars) return escaped;
    const note = "[Earlier log lines omitted to fit GitHub's issue size limit.]\n";
    const available = Math.max(0, maxChars - note.length);
    return `${note}${tailLines(escaped, available)}`;
}

export function sanitizeReportForIssue(report) {
    const answers = {};
    for (const [questionId, value] of Object.entries(report.answers)) {
        answers[questionId] = sanitizePlayerText(value);
    }

    let session = null;
    if (report.session) {
        const logs = {};
        for (const name of ALLOWED_LOG_NAMES) {
            if (report.session.logs[name]) {
                logs[name] = redactPaths(report.session.logs[name]);
            }
        }
        session = {
            launcher_version: sanitizePlayerText(report.session.launcher_version),
            runtime_version: sanitizePlayerText(report.session.runtime_version),
            os: sanitizePlayerText(report.session.os),
            architecture: sanitizePlayerText(report.session.architecture),
            packs: report.session.packs.map((pack) => ({
                id: sanitizePlayerText(pack.id),
                version: sanitizePlayerText(pack.version),
                enabled: pack.enabled,
            })),
            logs,
        };
    }

    return {
        category: report.category,
        title: sanitizeTitleText(report.title),
        description: sanitizePlayerText(report.description),
        severity: report.severity,
        frequency: report.frequency,
        steps: sanitizePlayerText(report.steps),
        answers,
        session,
        crash_report_id: report.crash_report_id,
        hasDiscord: report.discord !== null,
    };
}

export function buildIssueTitle(sanitizedReport) {
    const categoryLabel = CATEGORY_LABELS[sanitizedReport.category];
    return `${categoryLabel}: ${sanitizedReport.title}`.slice(0, MAX_TITLE_CHARS);
}

export function buildIssueBody({
    reportId,
    sanitizedReport,
    screenshotCount,
    mediaBaseUrl,
    overflow = false,
}) {
    const sections = [];
    if (overflow) {
        sections.push(
            "Daily new-issue limit reached. This player report is in the overflow queue.",
        );
    }

    const session = sanitizedReport.session;
    const launcherVersion = session?.launcher_version?.trim() || "";
    const runtimeVersion = session?.runtime_version?.trim() || "";
    const versionSummary =
        launcherVersion || runtimeVersion
            ? `${launcherVersion || "—"} / ${runtimeVersion || "—"}`
            : "";
    const osName = session?.os?.trim() || "";
    const archName = session?.architecture?.trim() || "";
    const osSummary = osName ? (archName ? `${osName} (${archName})` : osName) : archName;
    const enabledPacksCount = session
        ? String(session.packs.filter((pack) => pack.enabled).length)
        : "";

    const summaryRows = [
        ["Category", CATEGORY_LABELS[sanitizedReport.category]],
        ["Severity", sanitizedReport.severity],
        ["Frequency", sanitizedReport.frequency],
        ["Launcher / Runtime", versionSummary],
        ["OS", osSummary],
        ["Enabled packs", enabledPacksCount],
    ];
    const tableLines = [
        "| Field | Value |",
        "| --- | --- |",
        ...summaryRows.map(([label, value]) => `| ${label} | ${escapeTableCell(value)} |`),
    ];
    sections.push(tableLines.join("\n"));

    // crash_report_archive stores normalized crash reports without GitHub issue URLs,
    // so link the related crash report by its ID.
    if (sanitizedReport.crash_report_id) {
        sections.push(`Related crash report id: \`${sanitizedReport.crash_report_id}\``);
    }

    sections.push(`### Description\n\n${renderFencedText(sanitizedReport.description)}`);

    if (sanitizedReport.steps.trim().length > 0) {
        sections.push(`### Steps to reproduce\n\n${renderFencedText(sanitizedReport.steps)}`);
    }

    const answerEntries = Object.entries(sanitizedReport.answers);
    if (answerEntries.length > 0) {
        const answerBlocks = answerEntries.map(
            ([questionId, answerText]) =>
                `**\`${questionId}\`**\n\n${renderFencedText(answerText)}`,
        );
        sections.push(`### Additional answers\n\n${answerBlocks.join("\n\n")}`);
    }

    if (screenshotCount > 0) {
        const imageLines = [];
        for (let index = 0; index < screenshotCount; index++) {
            imageLines.push(`![Screenshot ${index + 1}](${mediaBaseUrl}/${reportId}/${index})`);
        }
        sections.push(`### Screenshots\n\n${imageLines.join("\n")}`);
    }

    const footerLines = [`Report id: ${reportId}`];
    if (sanitizedReport.hasDiscord) {
        footerLines.push(`Reporter left a Discord contact (report id ${reportId}).`);
    }
    const footer = footerLines.join("\n");

    const baseContent = sections.join("\n\n");
    const logEntries = session
        ? ALLOWED_LOG_NAMES.filter((name) => typeof session.logs[name] === "string").map((name) => [
              name,
              session.logs[name],
          ])
        : [];

    if (logEntries.length === 0) {
        const combined = `${baseContent}\n\n${footer}`;
        return combined.length <= MAX_ISSUE_BODY_CHARS
            ? combined
            : `${baseContent.slice(0, Math.max(0, MAX_ISSUE_BODY_CHARS - footer.length - 2))}\n\n${footer}`;
    }

    const logsHeader = "\n\n### Logs\n\n";
    let body = `${baseContent}${logsHeader}`;
    const footerReserve = footer.length + 4;
    for (let index = 0; index < logEntries.length; index++) {
        const [name, content] = logEntries[index];
        const remainingEntries = logEntries.length - index;
        const wrapperOverhead =
            `<details>\n<summary>${name}</summary>\n\n\`\`\`text\n\n\`\`\`\n\n</details>\n\n`
                .length;
        const remainingChars = MAX_ISSUE_BODY_CHARS - body.length - footerReserve - wrapperOverhead;
        const perLogBudget = Math.floor(remainingChars / remainingEntries);
        if (perLogBudget < 128 || remainingChars < 128) {
            body += "Additional log excerpts omitted to fit GitHub's issue size limit.\n\n";
            break;
        }
        const excerpt = trimLogForBody(content, perLogBudget).trimEnd();
        body += `<details>\n<summary>${name}</summary>\n\n\`\`\`text\n${excerpt}\n\`\`\`\n\n</details>\n\n`;
    }

    const finalBody = `${body.trimEnd()}\n\n${footer}`;
    if (finalBody.length <= MAX_ISSUE_BODY_CHARS) return finalBody;
    const prefixLimit = Math.max(0, MAX_ISSUE_BODY_CHARS - footer.length - 2);
    return `${finalBody.slice(0, prefixLimit).trimEnd()}\n\n${footer}`;
}
