import datetime as dt
import io
import json
import tempfile
import unittest
import urllib.error
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import Mock, patch

import discord_changelog as dc

DAY = "2026-11-26"
WEBHOOK = "https://discord.com/api/webhooks/123456789012345678/" + "a" * 60
TARGET = {"type": 1, "guild_id": dc.GUILD, "channel_id": dc.CHANNEL}
NAME = f"discord-changelog-reservation-{DAY}"
RECEIPT = {"id": "912345678901234567", "channel_id": dc.CHANNEL}


def inputs(*bullets, version="1.0.58 Preview", day=DAY):
    return {"date": day, "version": version, "bullets": json.dumps(bullets)}


def grouped(**sections):
    return {**inputs(), "bullets": json.dumps(sections)}


def listing(*ids):
    return {
        "total_count": len(ids),
        "artifacts": [{"name": NAME, "id": value, "expired": False} for value in ids],
    }


class ChangelogTests(unittest.TestCase):
    def test_format_and_mentions(self):
        _, result = dc.format_payload(inputs("Fixed <@123> and @everyone"), DAY)
        self.assertEqual(result["allowed_mentions"], {"parse": []})
        self.assertTrue(result["flags"] & 4096)
        for expected in ("What Changed Today", dc.WEBSITE, dc.YOUTUBE, "1.0.58 Preview"):
            self.assertIn(expected, result["content"])

    def test_section_order_and_footer(self):
        _, result = dc.format_payload(
            grouped(known_issues=["Crash still open"], updates=["Fixed a physics issue"]), DAY
        )
        self.assertIn(
            "**Updates & Changes**\n- Fixed a physics issue\n\n"
            "**Known Issues and Bugs**\n- Crash still open",
            result["content"],
        )
        self.assertTrue(result["flags"] & 4096)
        for item in ("1.0.58 Preview", dc.WEBSITE, dc.YOUTUBE):
            self.assertIn(item, result["content"])

    def test_single_sections_and_legacy(self):
        for value, shown, hidden in (
            (inputs("Fixed an issue"), "Updates & Changes", "Known Issues and Bugs"),
            (grouped(updates=["Fixed an issue"]), "Updates & Changes", "Known Issues and Bugs"),
            (
                grouped(updates=[], known_issues=["Open issue"]),
                "Known Issues and Bugs",
                "Updates & Changes",
            ),
        ):
            with self.subTest(value=value):
                _, result = dc.format_payload(value, DAY)
                self.assertIn(f"**{shown}**", result["content"])
                self.assertNotIn(hidden, result["content"])

    def test_grouped_shape_and_limits(self):
        for value in (
            grouped(updates=[], known_issues=[]),
            grouped(known_issues=None),
            grouped(known_issue=["typo"]),
            grouped(updates=["x"], known_issues="not a list"),
            grouped(updates=["x"], known_issues=["bad\nline"]),
            grouped(updates=["x"] * 30, known_issues=["y"] * 31),
            {**inputs(), "bullets": '{"updates":[],"updates":["duplicate"]}'},
        ):
            with self.subTest(value=value), self.assertRaises(dc.ChangelogError):
                dc.format_payload(value, DAY)
        dc.format_payload(grouped(updates=["x"] * 30, known_issues=["y"] * 30), DAY)

    def test_grouped_embed_lengths_include_headings(self):
        _, result = dc.format_payload(grouped(updates=["a" * 2050], known_issues=["Open"]), DAY)
        body = result["embeds"][0]["description"]
        self.assertIn("**Updates & Changes**", body)
        self.assertIn("**Known Issues and Bugs**\n- Open", body)
        self.assertTrue(result["flags"] & 4096)
        _, edge = dc.format_payload(grouped(updates=["a" * 2050], known_issues=["b"]), DAY)
        remaining = 4096 - dc.units(edge["embeds"][0]["description"])
        dc.format_payload(grouped(updates=["a" * 2050], known_issues=["b" * (remaining + 1)]), DAY)
        with self.assertRaises(dc.ChangelogError):
            dc.format_payload(
                grouped(updates=["a" * 2050], known_issues=["b" * (remaining + 2)]), DAY
            )

    def test_oversized_not_truncated(self):
        _, result = dc.format_payload(inputs("a" * 2050, "last item"), DAY)
        self.assertIn("last item", result["embeds"][0]["description"])
        with self.assertRaises(dc.ChangelogError):
            dc.format_payload(inputs("😃" * 2080), DAY)

    def test_bad_payloads(self):
        for value in (
            inputs(),
            inputs(" "),
            inputs("bad\nnew line"),
            inputs("bad\ud800"),
            inputs("x", version="no"),
            inputs("x", day="2026-11-25"),
            {"date": DAY, "version": "1.0.0", "bullets": "{}"},
        ):
            with self.subTest(value=value), self.assertRaises(dc.ChangelogError):
                dc.format_payload(value, DAY)

    def test_wrong_or_missing_webhook(self):
        for url in ("", WEBHOOK.replace("discord.com", "example.com"), WEBHOOK + "?wait=true"):
            request = Mock()
            with self.assertRaises(dc.ChangelogError):
                dc.check_webhook(url, request)
            request.assert_not_called()
        for data in ({**TARGET, "channel_id": "wrong"}, {**TARGET, "guild_id": "wrong"}, {}):
            with self.assertRaisesRegex(dc.ChangelogError, "destination mismatch"):
                dc.check_webhook(WEBHOOK, Mock(return_value=data))

    def test_preflight_fails_closed(self):
        for data in (listing(25), {"total_count": 1, "artifacts": []}, {}):
            request = Mock(return_value=data)
            with self.assertRaises(dc.ChangelogError):
                dc.reserve_preflight(NAME, "token", WEBHOOK, request)
            self.assertEqual(request.call_count, 1)
        request = Mock(side_effect=[listing(), TARGET])
        dc.reserve_preflight(NAME, "token", WEBHOOK, request)
        self.assertEqual(request.call_count, 2)

    def test_success_returns_message_link(self):
        request = Mock(side_effect=[listing(42), TARGET, RECEIPT])
        link = dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY)
        self.assertTrue(link.endswith("/" + RECEIPT["id"]))
        self.assertEqual(request.call_args.args, (WEBHOOK + "?wait=true",))
        self.assertEqual(request.call_count, 3)

    def test_failures_never_retry(self):
        for response in (
            {"id": "wrong"},
            {**RECEIPT, "channel_id": "wrong"},
            dc.ChangelogError("HTTP 429"),
            dc.ChangelogError("timeout"),
        ):
            request = Mock(side_effect=[listing(42), TARGET, response])
            with self.assertRaisesRegex(dc.ChangelogError, "do not rerun"):
                dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY)
            self.assertEqual(request.call_count, 3)

    def test_missing_or_duplicate_reservation_blocks_post(self):
        cases = [
            ([listing(41)], [], False, 0),
            ([listing(41, 42)], [], False, 0),
            ([listing(), listing(41)], [1], False, 0),
            ([listing()] * 4, [1, 2, 4], False, 0),
            ([listing(), listing(), listing(), listing(42), TARGET, RECEIPT], [1, 2, 4], True, 1),
            ([listing(42), TARGET, dc.DiscordRateLimit(1.5), listing()], [1.75], False, 1),
        ]
        for responses, delays, ok, expected_posts in cases:
            request = Mock(side_effect=responses)
            waits = []
            if ok:
                dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY, waits.append)
            else:
                with self.assertRaises(dc.ChangelogError):
                    dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY, waits.append)
            self.assertEqual(waits, delays)
            self.assertEqual(request.call_count, len(responses))
            posts = [call.args[0] for call in request.call_args_list if "payload" in call.kwargs]
            self.assertEqual(posts, [WEBHOOK + "?wait=true"] * expected_posts)

    def test_date_changes_before_post(self):
        request = Mock(side_effect=[listing(42), TARGET])
        today = Mock(side_effect=[DAY, "2026-11-27"])
        with self.assertRaisesRegex(dc.ChangelogError, "no longer current"):
            dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, today)
        self.assertEqual(request.call_count, 2)

    def test_context_guards(self):
        env = {
            "GITHUB_EVENT_NAME": "workflow_dispatch",
            "GITHUB_REPOSITORY": dc.REPO,
            "GITHUB_REF": dc.REF,
            "GITHUB_RUN_ATTEMPT": "1",
        }
        dc.check_live_context({"live": "true"}, env)
        for key, wrong in (
            ("GITHUB_RUN_ATTEMPT", "2"),
            ("GITHUB_REF", "refs/heads/main"),
            ("GITHUB_REPOSITORY", "example/fork"),
            ("GITHUB_EVENT_NAME", "push"),
        ):
            with self.assertRaises(dc.ChangelogError):
                dc.check_live_context({"live": "true"}, {**env, key: wrong})
        with self.assertRaises(dc.ChangelogError):
            dc.check_live_context({"live": "false"}, env)

    def test_transport_redirect_timeout_and_provider_errors(self):
        self.assertIsNone(dc.NoRedirect().redirect_request(None, None, 302, "", {}, "elsewhere"))
        for error in (
            TimeoutError(WEBHOOK),
            urllib.error.HTTPError(WEBHOOK, 429, WEBHOOK, {}, None),
        ):
            with patch.object(dc.urllib.request, "build_opener") as build:
                build.return_value.open.side_effect = error
                with self.assertRaises(dc.ChangelogError) as caught:
                    dc.read_json(WEBHOOK, payload={})
                self.assertNotIn(WEBHOOK, str(caught.exception))
                self.assertEqual(build.return_value.open.call_count, 1)

    def test_dry_entry_point_never_requests_or_reserves(self):
        with tempfile.TemporaryDirectory() as directory:
            event_file = Path(directory) / "event.json"
            event_file.write_text(
                json.dumps({"inputs": grouped(updates=["Fixed a bug"], known_issues=["Open bug"])}),
                encoding="utf-8",
            )
            with (
                patch.dict(dc.os.environ, {"GITHUB_EVENT_PATH": str(event_file)}, clear=True),
                patch.object(dc, "today_mountain", return_value=DAY),
                patch.object(dc, "reserve_preflight") as reserve,
                patch.object(dc, "send_once") as send,
                redirect_stdout(io.StringIO()) as output,
            ):
                dc.main(["sender", "dry"])
                reserve.assert_not_called()
                send.assert_not_called()
                self.assertIn("Dry run", output.getvalue())

    def test_queue_accepts_exactly_one_owner_payload_for_today(self):
        def record(day=DAY, author=dc.QUEUE_OWNER_ID, value=None):
            if value is None:
                value = {"version": "1.0.62-preview", "updates": ["Fixed X"], "known_issues": []}
            return {
                "user": {"id": author}, "author_association": "OWNER",
                "body": f"<!-- corecritical-discord-nightly:{day} -->\n" + json.dumps(value),
                "created_at": f"{day}T19:00:00Z",
            }

        today = record()
        result = dc.staged_inputs([record("2026-11-25"), today, record(author=123)], DAY)
        self.assertEqual(result["version"], "1.0.62-preview")
        self.assertTrue(result["live"])
        self.assertIsNone(dc.staged_inputs([record(value={"skip": True})], DAY))
        for comments in (
            [], [today, today], [record(author=123)], [record("2026-11-25")],
            [{**today, "created_at": f"{DAY}T04:00:00Z"}], [{**today, "created_at": None}],
            [record(value={"skip": 1})], [record(value={"version": "1.0.62-preview"})],
            [record(value={"version": "invalid", "updates": ["x"], "known_issues": []})],
            [record("2026-11-25")] * 99 + [today],
        ):
            with self.subTest(count=len(comments)), self.assertRaises(dc.ChangelogError):
                dc.staged_inputs(comments, DAY)

    def test_collection_requires_locked_issue(self):
        env = {
            "GITHUB_EVENT_NAME": "schedule", "GITHUB_REPOSITORY": dc.REPO,
            "GITHUB_REF": dc.REF, "GITHUB_RUN_ATTEMPT": "1", "GH_TOKEN": "fixture",
        }
        request = Mock(return_value={"locked": False})
        with self.assertRaisesRegex(dc.ChangelogError, "must be locked"):
            dc.collect_nightly(DAY, env, request)
        request.assert_called_once()
        request = Mock(side_effect=[{"locked": True}, [{
            "user": {"id": dc.QUEUE_OWNER_ID}, "author_association": "OWNER",
            "created_at": f"{DAY}T19:00:00Z",
            "body": f"<!-- corecritical-discord-nightly:{DAY} -->\n" + json.dumps({"skip": True}),
        }]])
        self.assertIsNone(dc.collect_nightly(DAY, env, request))
        self.assertIn(f"/issues/{dc.QUEUE_ISSUE}/comments?", request.call_args.args[0])

    def test_only_explicit_rate_limit_retries_and_rechecks_destination(self):
        request = Mock(side_effect=[listing(42), TARGET, dc.DiscordRateLimit(1.5), listing(42), TARGET, RECEIPT])
        sleep = Mock()
        self.assertTrue(dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY, sleep))
        sleep.assert_called_once_with(1.75)
        self.assertEqual(request.call_count, 6)
        request = Mock(side_effect=[listing(42), TARGET, dc.DiscordRateLimit(1.5), listing(42), TARGET, dc.DiscordRateLimit(1.5)])
        with self.assertRaisesRegex(dc.ChangelogError, "both attempts"):
            dc.send_once(NAME, DAY, "42", "token", WEBHOOK, {}, request, lambda: DAY, Mock())
        self.assertEqual(request.call_count, 6)

    def test_rate_limit_header_is_scoped_and_bounded(self):
        for url, headers, expected in (
            (WEBHOOK + "?wait=true", {"Retry-After": "1.5"}, dc.DiscordRateLimit),
            (WEBHOOK, {"Retry-After": "999"}, dc.ChangelogError),
            ("https://api.github.com/example", {"Retry-After": "1.5"}, dc.ChangelogError),
        ):
            with patch.object(dc.urllib.request, "build_opener") as build:
                build.return_value.open.side_effect = urllib.error.HTTPError(url, 429, url, headers, None)
                with self.assertRaises(expected) as caught:
                    dc.read_json(url, payload={})
                self.assertIs(type(caught.exception), expected)
                self.assertNotIn(url, str(caught.exception))

    def test_collect_dry_validates_without_webhook_or_reservation(self):
        env = {
            "GITHUB_EVENT_NAME": "schedule", "GITHUB_REPOSITORY": dc.REPO,
            "GITHUB_REF": dc.REF, "GITHUB_RUN_ATTEMPT": "1",
        }
        response = {**grouped(updates=["Fixed X"]), "live": True}
        with (
            patch.dict(dc.os.environ, env, clear=True),
            patch.object(dc, "today_mountain", return_value=DAY),
            patch.object(dc, "collect_nightly", return_value=response),
            patch.object(dc, "check_webhook") as webhook,
            patch.object(dc, "reservations") as reservation,
            patch.object(dc, "action_output") as output,
        ):
            dc.main(["sender", "collect"])
            webhook.assert_not_called()
            reservation.assert_not_called()
            self.assertEqual(output.call_args_list[0].args, ("ready", "true"))
            self.assertEqual(json.loads(output.call_args_list[1].args[1]), response)

    def test_nightly_context_requires_activation_and_first_run(self):
        env = {
            "GITHUB_EVENT_NAME": "schedule", "GITHUB_REPOSITORY": dc.REPO,
            "GITHUB_REF": dc.REF, "GITHUB_RUN_ATTEMPT": "1", "NIGHTLY_LIVE": "true",
        }
        dc.check_live_context({"live": True}, env)
        for wrong in ({"NIGHTLY_LIVE": ""}, {"GITHUB_RUN_ATTEMPT": "2"}, {"GITHUB_EVENT_NAME": "push"}):
            with self.assertRaises(dc.ChangelogError):
                dc.check_live_context({"live": True}, {**env, **wrong})

    def test_scheduled_recovery_skips_existing_reservation(self):
        data = {**grouped(updates=["Fixed X"]), "live": True}
        env = {
            "GITHUB_EVENT_NAME": "schedule", "GITHUB_REPOSITORY": dc.REPO, "GITHUB_REF": dc.REF,
            "GITHUB_RUN_ATTEMPT": "1", "NIGHTLY_LIVE": "true", "NIGHTLY_INPUTS": json.dumps(data),
        }
        with (
            patch.dict(dc.os.environ, env, clear=True),
            patch.object(dc, "today_mountain", return_value=DAY),
            patch.object(dc, "reservations", return_value=[42]),
            patch.object(dc, "check_webhook") as check_webhook,
            patch.object(dc, "send_once") as send,
            patch.object(dc, "action_output") as output,
        ):
            dc.main(["sender", "reserve"])
            check_webhook.assert_not_called()
            send.assert_not_called()
            output.assert_called_once_with("send", "false")

    def test_mountain_date_in_winter_and_summer(self):
        datetime = dt.datetime
        for month, date in ((1, "2026-01-14"), (7, "2026-07-14")):
            instant = datetime(2026, month, 15, 3, tzinfo=dt.UTC)
            with patch.object(dc.dt, "datetime") as clock:
                clock.now.side_effect = instant.astimezone
                self.assertEqual(dc.today_mountain(), date)


if __name__ == "__main__":
    unittest.main()
