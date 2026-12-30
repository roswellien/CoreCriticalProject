"""Validate and send a curated CoreCritical changelog, once per Mountain date."""

import datetime as dt
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from zoneinfo import ZoneInfo

REPO = "roswellien/CoreCriticalProject"
REF = "refs/heads/develop"
QUEUE_ISSUE = 731
MAX_RATE_LIMIT_WAIT = 90
QUEUE_OWNER_ID = 234812136
GUILD = "1562413268843110492"
CHANNEL = "1575495199998742598"
WEBSITE = "https://corecritical.dev/"
YOUTUBE = "https://www.youtube.com/channel/UC0YGz5FEh7-ij1miUmXECiw/videos"
WEBHOOK = re.compile(
    r"https://discord\.com/api(?:/v10)?/webhooks/[0-9]{17,22}/[\w-]{30,200}", re.ASCII
)
VERSION = re.compile(r"[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}(?:[- ]preview)?", re.IGNORECASE)
SNOWFLAKE = re.compile(r"[0-9]{17,22}")
DATE = re.compile(r"[0-9]{4}-[0-9]{2}-[0-9]{2}")


class ChangelogError(Exception):
    """A safe, fixed diagnostic that never includes transport details."""


class DiscordRateLimit(ChangelogError):
    """An explicit Discord rejection with a bounded retry delay."""
    def __init__(self, seconds):
        super().__init__("Discord rate limited delivery")
        self.seconds = seconds


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, msg, headers, newurl):
        return None


def mountain_zone():
    return ZoneInfo("America/Denver")


def today_mountain():
    return dt.datetime.now(mountain_zone()).date().isoformat()


def units(text):
    return len(text.encode("utf-16-le")) // 2


SECTION_TITLES = (
    ("updates", "Updates & Changes"),
    ("known_issues", "Known Issues and Bugs"),
)


def unique_fields(pairs):
    fields = {}
    for key, value in pairs:
        if key in fields:
            raise ChangelogError("Duplicate changelog section")
        fields[key] = value
    return fields


def changelog_sections(raw):
    if not isinstance(raw, str) or len(raw) > 24000:
        raise ChangelogError("Bullet input must be bounded JSON")
    try:
        decoded = json.loads(raw, object_pairs_hook=unique_fields)
    except (ValueError, RecursionError):
        raise ChangelogError("Bullet input must be valid JSON") from None
    if isinstance(decoded, list):
        decoded = {"updates": decoded}
    if not isinstance(decoded, dict) or decoded.keys() - {key for key, _ in SECTION_TITLES}:
        raise ChangelogError("Use an array or the updates and known_issues sections")

    sections = []
    count = 0
    for key, title in SECTION_TITLES:
        bullets = decoded.get(key, [])
        if not isinstance(bullets, list):
            raise ChangelogError("Each changelog section must be an array")
        count += len(bullets)
        if count > 60:
            raise ChangelogError("Supply 1 to 60 substantive bullets across both sections")
        if not bullets:
            continue
        for bullet in bullets:
            if not isinstance(bullet, str) or not bullet.strip():
                raise ChangelogError("Every bullet must be nonempty text")
            if any(
                ord(c) < 32 or 127 <= ord(c) <= 159 or 0xD800 <= ord(c) <= 0xDFFF for c in bullet
            ):
                raise ChangelogError("Use a single line without control characters per bullet")
        lines = "\n".join(f"- {bullet.strip()}" for bullet in bullets)
        sections.append(f"**{title}**\n{lines}")
    if not count:
        raise ChangelogError("Supply 1 to 60 substantive bullets across both sections")
    return "\n\n".join(sections)


def format_payload(inputs, today):
    if not isinstance(inputs, dict):
        raise ChangelogError("Inputs are missing")
    day = inputs.get("date")
    if not isinstance(day, str) or not DATE.fullmatch(day) or day != today:
        raise ChangelogError("Use the current Mountain calendar date")
    version = inputs.get("version")
    if not isinstance(version, str) or not VERSION.fullmatch(version):
        raise ChangelogError("Use a verified public version number")
    changes = changelog_sections(inputs.get("bullets"))
    heading = f"CoreCritical MW3 Recomp | What Changed Today | {day}"
    footer = (
        f"*Latest version: {version}. Don’t forget to update!*\n\n"
        f"Enjoying CoreCritical? Share the [project website]({WEBSITE}) "
        f"or our [YouTube channel]({YOUTUBE})."
    )
    body = f"{changes}\n\n{footer}"
    content = f"**{heading}**\n\n{body}"
    payload = {"allowed_mentions": {"parse": []}, "flags": 4096}
    if units(content) <= 2000:
        payload["content"] = content
        payload["flags"] |= 4
    elif units(body) <= 4096:
        payload["embeds"] = [{"title": heading, "description": body}]
    else:
        raise ChangelogError("Changelog exceeds a single Discord post; nothing was truncated")
    return day, payload


def read_json(url, *, headers=None, payload=None, max_bytes=131072, response_type=dict):
    request = urllib.request.Request(
        url,
        headers={"User-Agent": "CoreCritical-Discord-Changelog", **(headers or {})},
        data=None if payload is None else json.dumps(payload).encode("utf-8"),
    )
    if payload is not None:
        request.add_header("Content-Type", "application/json")
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect())
    try:
        with opener.open(request, timeout=12) as response:
            raw = response.read(max_bytes + 1)
            if len(raw) > max_bytes:
                raise ChangelogError("Provider response exceeded the limit")
            result = json.loads(raw)
    except urllib.error.HTTPError as error:
        with error:
            if error.code == 429 and payload is not None and WEBHOOK.fullmatch(url.removesuffix("?wait=true")):
                retry = error.headers.get("Retry-After", "") if error.headers is not None else ""
                if re.fullmatch(r"[0-9]{1,4}(?:\.[0-9]{1,6})?", retry):
                    wait = float(retry)
                    if 0 <= wait <= MAX_RATE_LIMIT_WAIT:
                        raise DiscordRateLimit(wait) from None
            raise ChangelogError(f"Provider rejected request (HTTP {error.code})") from None
    except (OSError, ValueError, RecursionError):
        raise ChangelogError("Provider response unavailable or invalid") from None
    if not isinstance(result, response_type):
        raise ChangelogError("Provider returned unexpected data")
    return result


def check_webhook(url, request=read_json):
    if not WEBHOOK.fullmatch(url):
        raise ChangelogError("A valid Discord webhook secret is required")
    webhook = request(url)
    if (
        webhook.get("type") != 1
        or webhook.get("guild_id") != GUILD
        or webhook.get("channel_id") != CHANNEL
    ):
        raise ChangelogError("Discord destination mismatch; no message sent")


def reservations(name, token, request=read_json):
    if not token:
        raise ChangelogError("GitHub reservation access is unavailable")
    query = urllib.parse.urlencode({"name": name, "per_page": 100})
    data = request(
        f"https://api.github.com/repos/{REPO}/actions/artifacts?{query}",
        headers={
            "Authorization": f"Bearer {token}",
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28",
        },
    )
    artifacts = data.get("artifacts")
    if not isinstance(artifacts, list) or data.get("total_count") != len(artifacts):
        raise ChangelogError("Unable to verify the complete reservation list")
    if any(
        not isinstance(item, dict)
        or item.get("name") != name
        or type(item.get("id")) is not int
        or type(item.get("expired")) is not bool
        for item in artifacts
    ):
        raise ChangelogError("Unexpected GitHub reservation data")
    return [item["id"] for item in artifacts if not item["expired"]]


def reserve_preflight(name, token, webhook, request=read_json):
    if reservations(name, token, request):
        raise ChangelogError("This date already has a send reservation")
    check_webhook(webhook, request)


def send_once(
    name, day, artifact_id, token, webhook, payload, request=read_json, today=today_mountain, sleep=time.sleep
):
    if not re.fullmatch(r"[1-9][0-9]{0,21}", artifact_id):
        raise ChangelogError("A verified reservation ID is required")
    for attempt in range(2):
        validated = reservations(name, token, request)
        if attempt == 0:
            for delay in (1, 2, 4):
                if validated:
                    break
                sleep(delay)
                validated = reservations(name, token, request)
        if validated != [int(artifact_id)]:
            raise ChangelogError("The unique send reservation is not visible")
        if today() != day:
            raise ChangelogError("The report date is no longer current")
        check_webhook(webhook, request)
        if today() != day:
            raise ChangelogError("The report date is no longer current")
        try:
            delivered = request(webhook + "?wait=true", payload=payload)
            break
        except DiscordRateLimit as error:
            if attempt == 1:
                raise ChangelogError("Discord rate limited both attempts; no message sent") from None
            sleep(error.seconds + 0.25)
        except ChangelogError:
            raise ChangelogError("Discord delivery not confirmed; do not rerun") from None
    message_id = delivered.get("id")
    if (
        not isinstance(message_id, str)
        or not SNOWFLAKE.fullmatch(message_id)
        or delivered.get("channel_id") != CHANNEL
    ):
        raise ChangelogError("Discord delivery not confirmed; do not rerun")
    return f"https://discord.com/channels/{GUILD}/{CHANNEL}/{message_id}"


def staged_inputs(comments, day):
    """Return one same-day owner-staged report, or None for an explicit no-update entry."""
    if not isinstance(comments, list) or len(comments) >= 100:
        raise ChangelogError("Cannot verify the complete nightly queue")
    marker = f"<!-- corecritical-discord-nightly:{day} -->\n"
    matches = []
    for comment in comments:
        if not isinstance(comment, dict):
            raise ChangelogError("Unexpected nightly queue data")
        author = comment.get("user")
        body = comment.get("body")
        if (
            isinstance(author, dict)
            and author.get("id") == QUEUE_OWNER_ID
            and comment.get("author_association") == "OWNER"
            and isinstance(body, str)
            and body.startswith(marker)
        ):
            try:
                created = dt.datetime.strptime(comment["created_at"], "%Y-%m-%dT%H:%M:%SZ")
                created_day = created.replace(tzinfo=dt.timezone.utc).astimezone(mountain_zone()).date().isoformat()
            except (KeyError, TypeError, ValueError):
                raise ChangelogError("Cannot verify nightly record creation date") from None
            if created_day == day:
                matches.append(body[len(marker):])
    if len(matches) != 1 or len(matches[0]) > 16000:
        raise ChangelogError("Expected exactly one maintainer-staged report for today")
    try:
        report = json.loads(matches[0], object_pairs_hook=unique_fields)
    except (ValueError, RecursionError):
        raise ChangelogError("Invalid nightly queue JSON") from None
    if report == {"skip": True} and report["skip"] is True:
        return None
    if not isinstance(report, dict) or report.keys() != {"version", "updates", "known_issues"}:
        raise ChangelogError("Invalid nightly queue record")
    inputs = {
        "date": day,
        "version": report["version"],
        "bullets": json.dumps({k: report[k] for k, _ in SECTION_TITLES}),
        "live": True,
    }
    format_payload(inputs, day)
    return inputs


def action_output(name, value):
    with Path(os.environ["GITHUB_OUTPUT"]).open("a", encoding="utf-8") as output:
        print(f"{name}={value}", file=output)


def collect_nightly(day, environment, request=read_json):
    if (
        environment.get("GITHUB_EVENT_NAME") != "schedule"
        or environment.get("GITHUB_REPOSITORY") != REPO
        or environment.get("GITHUB_REF") != REF
        or environment.get("GITHUB_RUN_ATTEMPT") != "1"
        or not environment.get("GH_TOKEN")
    ):
        raise ChangelogError("Nightly collection requires the scheduled first run on develop")
    queue_url = f"https://api.github.com/repos/{REPO}/issues/{QUEUE_ISSUE}"
    headers = {
        "Authorization": f"Bearer {environment['GH_TOKEN']}",
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
    }
    queue = request(queue_url, headers=headers)
    if queue.get("locked") is not True:
        raise ChangelogError("Nightly staging issue must be locked to collaborators")
    start = dt.datetime.combine(dt.date.fromisoformat(day), dt.time(), mountain_zone())
    since = start.astimezone(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    query = urllib.parse.urlencode({"since": since, "per_page": 100})
    comments = request(
        f"{queue_url}/comments?{query}", headers=headers, max_bytes=262144, response_type=list
    )
    return staged_inputs(comments, day)


def check_live_context(inputs, environment):
    event = environment.get("GITHUB_EVENT_NAME")
    authorized_event = event == "workflow_dispatch" or (
        event == "schedule" and environment.get("NIGHTLY_LIVE") == "true"
    )
    if (
        inputs.get("live") not in (True, "true")
        or not authorized_event
        or environment.get("GITHUB_REPOSITORY") != REPO
        or environment.get("GITHUB_REF") != REF
        or environment.get("GITHUB_RUN_ATTEMPT") != "1"
    ):
        raise ChangelogError("Live sending requires an authorized first run on develop")


def main(argv):
    if len(argv) != 2 or argv[1] not in ("dry", "collect", "reserve", "send"):
        raise ChangelogError("Expected dry, collect, reserve, or send mode")
    mode = argv[1]
    today = today_mountain()
    scheduled = os.environ.get("GITHUB_EVENT_NAME") == "schedule"
    if mode == "collect":
        inputs = collect_nightly(today, os.environ)
        action_output("ready", "true" if inputs is not None else "false")
        if inputs is not None:
            action_output("inputs", json.dumps(inputs, ensure_ascii=True))
            print("Nightly dry validation passed; no Discord request or reservation")
        else:
            print("Maintainer marked today as having no changelog")
        return
    try:
        if scheduled:
            inputs = json.loads(os.environ["NIGHTLY_INPUTS"], object_pairs_hook=unique_fields)
        else:
            event = json.loads(Path(os.environ["GITHUB_EVENT_PATH"]).read_text(encoding="utf-8"))
            inputs = event.get("inputs") if isinstance(event, dict) else None
    except (KeyError, OSError, ValueError, RecursionError):
        raise ChangelogError("Cannot read the changelog inputs") from None
    day, payload = format_payload(inputs, today)
    if mode == "dry":
        print("Dry run: changelog payload validated; no Discord request or reservation")
        return

    check_live_context(inputs, os.environ)
    name = f"discord-changelog-reservation-{day}"
    token = os.environ.get("GH_TOKEN", "")
    webhook = os.environ.get("DISCORD_CHANGELOG_WEBHOOK_URL", "")
    if mode == "reserve":
        if scheduled:
            if reservations(name, token):
                print("Date already reserved; no new Discord request")
                action_output("send", "false")
                return
            check_webhook(webhook)
        else:
            reserve_preflight(name, token, webhook)
        marker = Path(os.environ["RUNNER_TEMP"]) / "discord-changelog-reservation.txt"
        marker.write_text(day + "\n", encoding="ascii")
        action_output("name", name)
        action_output("send", "true")
        return

    link = send_once(name, day, os.environ.get("RESERVATION_ID", ""), token, webhook, payload)
    print(f"Posted: {link}")
    with Path(os.environ["GITHUB_STEP_SUMMARY"]).open("a", encoding="utf-8") as summary:
        print(f"[Verified Discord message]({link})", file=summary)


if __name__ == "__main__":
    try:
        main(sys.argv)
    except (ChangelogError, OSError, KeyError) as error:
        print(
            str(error) if isinstance(error, ChangelogError) else "Runner configuration failed",
            file=sys.stderr,
        )
        sys.exit(1)
