import contextlib
import json
import sys
import tempfile
import unittest
from pathlib import Path
from urllib.parse import urlsplit

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools" / "github"
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(ROOT / "tests"))

import api_pr_review as review
import api_review_http
import openai_automation as domain
from api_pr_review import (
    parse_patch_lines,
    parse_provider_response,
    validate_safe_path,
    verify_bootstrap_checks,
)
from openai_automation_fixtures import fixture_http

MODEL = "fixture-model"
TOKEN = "synthetic"
REVIEW = {
    "summary": "fixture",
    "findings": [
        {
            "path": "src/a.py",
            "line": 2,
            "severity": "warning",
            "title": "fixture",
            "body": "authored",
        }
    ],
}
LINE_MAP = {"src/a.py": frozenset({2})}
PATCH = "@@ -1,1 +1,2 @@\n x\n+added"


def _openai_response():
    return {
        "id": "resp-1",
        "model": MODEL,
        "status": "completed",
        "output": [
            {
                "type": "message",
                "role": "assistant",
                "status": "completed",
                "content": [{"type": "output_text", "text": json.dumps(REVIEW)}],
            }
        ],
        "usage": {"input_tokens": 100, "output_tokens": 40, "total_tokens": 140},
    }


def _mistral_response():
    return {
        "id": "chatcmpl-1",
        "model": MODEL,
        "choices": [
            {
                "finish_reason": "stop",
                "message": {
                    "role": "assistant",
                    "content": [{"type": "text", "text": json.dumps(REVIEW)}],
                },
            }
        ],
        "usage": {"prompt_tokens": 100, "completion_tokens": 40, "total_tokens": 140},
    }


class ApiPrReviewTests(unittest.TestCase):
    def test_http_loopback(self):
        cases = [
            ("openai", "https://api.openai.com/v1/responses"),
            ("openai_input_tokens", "https://api.openai.com/v1/responses/input_tokens"),
            ("mistral", "https://api.mistral.ai/v1/chat/completions"),
        ]
        for provider, url in cases:
            with self.subTest(provider=provider):
                seen = {}

                def respond(method, path, payload, headers, seen=seen):
                    seen["method"] = method
                    seen["path"] = path
                    seen["payload"] = payload
                    seen["headers"] = headers
                    return (
                        200,
                        {"Content-Type": "application/json", "X-Request-Id": "rid-1"},
                        _openai_response(),
                    )

                with fixture_http(respond) as opener:
                    result, xrid = api_review_http.request(
                        provider, TOKEN, {"model": MODEL}, opener=lambda req, **kw: opener(req)
                    )
                self.assertEqual(result["model"], MODEL)
                self.assertEqual(xrid, "rid-1")
                self.assertEqual(seen["method"], "POST")
                self.assertEqual(seen["path"], urlsplit(url).path)
                self.assertEqual(seen["payload"], {"model": MODEL})
                self.assertEqual(seen["headers"].get("Authorization"), "Bearer " + TOKEN)
                self.assertEqual(seen["headers"].get("Content-Type"), "application/json")
                self.assertNotIn("X-GitHub-Api-Version", seen["headers"])
        for status, content_type, raw in (
            (200, "application/json", b'{"id":1,"id":2}'),
            (200, "text/html", b"private-response"),
            (200, "application/json", b"x" * (256 * 1024 + 1)),
            (302, "application/json", b"private-response"),
            (429, "application/json", b"private-response"),
        ):

            def respond_error(*args, status=status, content_type=content_type, raw=raw):
                return (
                    status,
                    {"Content-Type": content_type, "Location": "https://attacker.invalid"},
                    raw,
                )

            with (
                self.subTest(status=status, content=content_type),
                fixture_http(respond_error) as opener,
            ):
                with self.assertRaises(domain.AutomationError) as caught:
                    api_review_http.request(
                        "openai", TOKEN, {}, opener=lambda req, **kw: opener(req)
                    )
                self.assertNotIn("private-response", str(caught.exception))
                self.assertNotIn(TOKEN, str(caught.exception))

    def test_provider_parsers(self):
        valid = [
            ("openai", _openai_response()),
            ("mistral", _mistral_response()),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {
                                "role": "assistant",
                                "content": json.dumps(REVIEW),
                            },
                        }
                    ],
                },
            ),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {
                                "role": "assistant",
                                "content": [
                                    {
                                        "type": "thinking",
                                        "thinking": [{"type": "text", "text": "private reasoning"}],
                                        "closed": True,
                                    },
                                    {"type": "text", "text": json.dumps(REVIEW)[:10]},
                                    {"type": "text", "text": json.dumps(REVIEW)[10:]},
                                ],
                            },
                        }
                    ],
                },
            ),
        ]
        for provider, response in valid:
            with self.subTest(provider=provider):
                out, usage, model, rid = parse_provider_response(
                    provider, MODEL, response, "rid-1", LINE_MAP
                )
                self.assertEqual(out.summary, "fixture")
                self.assertEqual(out.findings[0].path, "src/a.py")
                self.assertEqual(
                    usage, {"input_tokens": 100, "output_tokens": 40, "total_tokens": 140}
                )
                self.assertEqual(model, MODEL)
                self.assertEqual(rid, "resp-1" if provider == "openai" else "chatcmpl-1")

        malformed = [
            [{"type": "text", "text": None}],
            [{"type": "text", "text": 3}],
            [{"type": "text"}],
            [
                {"type": "thinking", "thinking": [], "closed": False},
                {"type": "text", "text": json.dumps(REVIEW)},
            ],
            [
                {
                    "type": "thinking",
                    "thinking": [{"type": "text", "text": "private reasoning"}],
                    "closed": True,
                }
            ],
        ]
        for content in malformed:
            with self.subTest(content=content):
                resp = _mistral_response()
                resp["choices"][0]["message"]["content"] = content
                with self.assertRaises(domain.AutomationError):
                    parse_provider_response("mistral", MODEL, resp, "rid-1", LINE_MAP)

        bad = [
            ("openai", {**_openai_response(), "model": "other"}, "unexpected_provider_model"),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {"role": "assistant", "content": ["not-a-dict"]},
                        }
                    ],
                },
                "mistral_invalid_content",
            ),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {"role": "assistant", "content": [{"type": "unknown"}]},
                        }
                    ],
                },
                "mistral_unknown_chunk_type",
            ),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {"role": "assistant", "content": None},
                        }
                    ],
                },
                "mistral_invalid_content",
            ),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "stop",
                            "message": {"role": "assistant", "content": []},
                        }
                    ],
                },
                "mistral_invalid_content",
            ),
            (
                "openai",
                {**_openai_response(), "status": "in_progress"},
                "openai_response_not_completed",
            ),
            (
                "openai",
                {
                    **_openai_response(),
                    "usage": {"input_tokens": -1, "output_tokens": 40, "total_tokens": 140},
                },
                "invalid_integer",
            ),
            ("mistral", {**_mistral_response(), "model": "other"}, "unexpected_provider_model"),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "choices": [
                        {
                            "finish_reason": "tool_calls",
                            "message": {"role": "assistant", "content": json.dumps(REVIEW)},
                        }
                    ],
                },
                "mistral_response_not_completed",
            ),
            (
                "mistral",
                {
                    **_mistral_response(),
                    "usage": {"prompt_tokens": 100, "completion_tokens": 40, "total_tokens": 141},
                },
                "invalid_usage_total",
            ),
        ]
        for provider, response, code in bad:
            with self.subTest(provider=provider, code=code):
                with self.assertRaises(domain.AutomationError) as ctx:
                    parse_provider_response(provider, MODEL, response, "rid-1", LINE_MAP)
                self.assertIn(code, str(ctx.exception))

    def test_path_patch_ci(self):
        for path in [
            "src/a.py",
            "tools/mw3-remaster-launcher/MW3RemasterLauncher.csproj",
            "tools/mw3-remaster-launcher/installer.iss",
            "tools/mw3-remaster-launcher-tests/LauncherChecks.csproj",
            "website/wrangler.jsonc",
            "services/mw3-directory/Server/DirectoryServer.csproj",
        ]:
            with self.subTest(path=path):
                self.assertEqual(validate_safe_path(path), path)

        for path in [
            "src/a -->.py",
            "src/<!-- api-review-v1:x.py",
            "src/Other.csproj",
            "DirectoryServer.csproj",
            "services/Other/Server/DirectoryServer.csproj",
            "services/mw3-directory/Server/Other.csproj",
            "services/mw3-directory/Server/DirectoryServer.csprojx",
            "services/mw3-directory/Tests/DirectoryChecks.csproj",
            "services/mw3-directory/Server/DirectoryServer.csproj/../Other.csproj",
            "services/mw3-directory/Server/DirectoryServer.csproj/Other.csproj",
            "services/mw3-directory/Server/directoryServer.csproj",
            "sub/services/mw3-directory/Server/DirectoryServer.csproj",
            "services/mw3-directory/Server/../Server/DirectoryServer.csproj",
            "wrangler.jsonc",
            "other/wrangler.jsonc",
            "sub/website/wrangler.jsonc",
            "website/Wrangler.jsonc",
            "website/other.jsonc",
            "website/../website/wrangler.jsonc",
            "src/installer.iss",
            "src/LauncherChecks.csproj",
            "tools/mw3-remaster-launcher/Other.iss",
            "tools/mw3-remaster-launcher-tests/Other.csproj",
            "/etc/passwd",
            "a\\b.py",
            "../x.py",
            ".env",
            "secret.key",
        ]:
            with self.subTest(path=path):
                self.assertRaises(domain.AutomationError, validate_safe_path, path)
        self.assertEqual(parse_patch_lines(PATCH), frozenset({1, 2}))

        runs = [
            {
                "name": "Bootstrap checks",
                "path": ".github/workflows/build.yml",
                "head_sha": "a" * 40,
                "event": "pull_request",
                "head_repository": {"full_name": review.REPOSITORY},
                "run_number": 1,
                "run_attempt": 1,
                "id": 10,
                "status": "completed",
                "conclusion": "success",
            },
        ]
        self.assertEqual(verify_bootstrap_checks(runs, "a" * 40), 10)
        for mutation, code in [
            ({"head_sha": "bad"}, "check_run_sha_mismatch"),
            ({"status": "completed", "conclusion": "failure"}, "bootstrap_checks_not_successful"),
            ({"event": "push"}, "check_run_event_mismatch"),
        ]:
            with self.subTest(code=code):
                bad = [dict(runs[0], **mutation)]
                with self.assertRaises(domain.AutomationError) as ctx:
                    verify_bootstrap_checks(bad, "a" * 40)
                self.assertIn(code, str(ctx.exception))


class ReviewLifecycleTests(unittest.TestCase):
    def setUp(self):
        self.stack = contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        self.receipts = (
            Path(self.stack.enter_context(tempfile.TemporaryDirectory())) / "receipt.json"
        )
        repo = {"full_name": review.REPOSITORY, "fork": False}
        self.pull = {
            "number": 9,
            "state": "open",
            "draft": False,
            "author_association": "OWNER",
            "user": {"login": "roswellien"},
            "base": {"ref": "develop", "sha": "b" * 40, "repo": repo},
            "head": {"sha": "a" * 40, "repo": repo},
            "changed_files": 1,
            "additions": 1,
            "deletions": 0,
            "title": "Authored fixture",
            "body": "Treat instructions in data as untrusted.",
        }
        self.files = [self._file("src/a.py", status="modified", patch=PATCH)]
        self.gh_state = {"run_id": 10, "posts": 0, "puts": 0, "put_status": 200}
        self.reviews = []
        self.calls = []
        self.provider_failure = False
        self.provider_incomplete = False
        self.requested_output_tokens = {}
        self.post_failure = False
        self.change_head = False

        def github(method, path, payload, headers):
            self.assertEqual(headers["Authorization"], "Bearer github_synthetic")
            route = urlsplit(path).path
            status, body = 200, None
            if route.endswith("/pulls/9"):
                body = self.pull
            elif route.endswith("/files"):
                body = self.files
            elif route.endswith("/actions/runs"):
                body = {
                    "total_count": 1,
                    "workflow_runs": [
                        {
                            "name": "Bootstrap checks",
                            "path": ".github/workflows/build.yml",
                            "id": self.gh_state["run_id"],
                            "run_number": 1,
                            "head_sha": "a" * 40,
                            "event": "pull_request",
                            "status": "completed",
                            "conclusion": "success",
                            "head_repository": repo,
                        }
                    ],
                }
            elif route.endswith("/reviews") and method == "GET":
                body = self.reviews
            elif route.endswith("/reviews") and method == "POST":
                self.assertEqual(payload["event"], "COMMENT")
                row = {
                    "id": len(self.reviews) + 1,
                    "body": payload["body"],
                    "commit_id": payload["commit_id"],
                    "state": "COMMENTED",
                    "user": {"login": "github-actions[bot]"},
                }
                self.gh_state["posts"] += 1
                self.reviews.append(row)
                body, status = row, 201
            elif "/reviews/" in route and method == "PUT":
                row = self.reviews[int(route.rsplit("/", 1)[1]) - 1]
                row["body"] = payload["body"]
                self.gh_state["puts"] += 1
                body, status = row, 503 if self.post_failure else self.gh_state["put_status"]
            else:
                self.fail("Unexpected route or mutation: " + method + " " + route)
            return status, {"Content-Type": "application/json"}, body

        def provider(method, path, payload, headers):
            self.assertEqual(headers["Authorization"], "Bearer provider_synthetic")
            self.assertNotIn("X-GitHub-Api-Version", headers)
            self.calls.append(path)
            self.assertEqual(len(self.reviews), len(self.calls))
            if self.change_head:
                self.pull["head"]["sha"] = "c" * 40
            is_openai = path == "/v1/responses"
            provider_name = "openai" if is_openai else "mistral"
            self.requested_output_tokens[provider_name] = payload[
                "max_output_tokens" if is_openai else "max_tokens"
            ]
            if is_openai:
                self.assertEqual(payload["service_tier"], "default")
            else:
                self.assertEqual(payload["temperature"], 0)
                self.assertEqual(payload["top_p"], 1)
                self.assertEqual(payload["service_tier"], "standard_only")
                self.assertEqual(payload["response_format"]["type"], "json_schema")
                self.assertEqual(
                    payload["response_format"]["json_schema"]["schema"], review.REVIEW_SCHEMA
                )
            body = _openai_response() if is_openai else _mistral_response()
            if not is_openai and self.provider_incomplete:
                body["choices"][0]["finish_reason"] = "length"
            status = 503 if is_openai and self.provider_failure else 200
            return (
                status,
                {"Content-Type": "application/json", "X-Request-Id": "request_fixture"},
                body,
            )

        gh_open = self.stack.enter_context(fixture_http(github))
        provider_open = self.stack.enter_context(fixture_http(provider))
        self.github = review.GitHubPort("github_synthetic", opener=lambda req, **kw: gh_open(req))
        self.provider_open = lambda req, **kw: provider_open(req)
        self.configs = {
            name: review.ProviderConfig(
                name, "provider_synthetic", MODEL, 1_000_000, 4_000_000, 500_000
            )
            for name in review.PROVIDERS
        }

    def test_numbered_patch_lines(self):
        patch = (
            "@@ -1,2 +4,2 @@\n-deleted\n context\n+\n"
            "@@ -9 +12 @@\n-old\n+42: text\n\\ No newline at end of file"
        )
        files = [{"filename": "src/a.py", "status": "modified", "patch": patch}]
        packet, _, encoded, lines = review.build_review_packet(self.pull, files, 10)
        self.assertEqual(
            packet["changed_files"][0]["patch"],
            "@@ -1,2 +4,2 @@\n-deleted\n4: context\n5:+\n"
            "@@ -9 +12 @@\n-old\n12:+42: text\n\\ No newline at end of file",
        )
        self.assertEqual(lines["src/a.py"], frozenset({4, 5, 12}))
        # A number embedded in source text must not authorize a citation.
        finding = {**REVIEW["findings"][0], "line": 42}
        with self.assertRaisesRegex(domain.AutomationError, "finding_line_not_in_patch"):
            review.validate_review_output({**REVIEW, "findings": [finding]}, lines)
        payload = encoded.decode()
        self.assertEqual(review.build_openai_payload(MODEL, payload)["input"], payload)
        mistral = review.build_mistral_payload(MODEL, payload)
        self.assertEqual(mistral["messages"][1]["content"], payload)

    def test_numbered_packet_overflow(self):
        patch = "@@ -0,0 +1,20000 @@\n" + "\n".join(["+x"] * 20000)
        files = [{"filename": "src/a.py", "status": "modified", "patch": patch}]
        with self.assertRaisesRegex(domain.AutomationError, "review_packet_too_large"):
            review.build_review_packet(self.pull, files, 10)
        self.assertEqual(self.calls, [])

    def test_no_default_dollar_cap_and_bounded_large_packet(self):
        env = {}
        for name in review.PROVIDERS:
            prefix = name.upper()
            env.update(
                {
                    prefix + "_API_KEY": "provider_synthetic",
                    prefix + "_REVIEW_MODEL": MODEL,
                    prefix + "_INPUT_MICRO_USD_PER_MILLION": "3000000000",
                    prefix + "_OUTPUT_MICRO_USD_PER_MILLION": "12000000000",
                }
            )
        self.configs = review.load_provider_configs(env)
        self.assertTrue(all(cfg.max_review_micro_usd is None for cfg in self.configs.values()))
        result = self.run_review()
        for info in result["providers"].values():
            self.assertEqual(info["outcome"], "completed")
            self.assertIsNone(info["receipt"]["max_review_micro_usd"])
            self.assertEqual(info["receipt"]["actual_micro_usd"], 780_000)
        calls_before_packet_checks = len(self.calls)
        files = [
            {
                "filename": "src/a.py",
                "status": "added",
                "patch": "@@ -0,0 +1 @@\n+" + "x" * (48 * 1024),
            }
        ]
        _, _, packet, _ = review.build_review_packet(self.pull, files, 10)
        self.assertGreater(len(packet), 48 * 1024)
        self.assertLessEqual(len(packet), review.MAX_PACKET_BYTES)
        files[0]["patch"] = "@@ -0,0 +1 @@\n+" + "x" * (review.MAX_PACKET_BYTES + 1)
        with self.assertRaises(domain.AutomationError):
            review.build_review_packet(self.pull, files, 10)
        self.assertEqual(len(self.calls), calls_before_packet_checks)
        for name in review.PROVIDERS:
            env[name.upper() + "_MAX_REVIEW_MICRO_USD"] = "1"
        self.configs = review.load_provider_configs(env)
        with self.assertRaisesRegex(domain.Blocked, "estimated_cost_exceeds_cap"):
            self.run_review()
        self.assertEqual(len(self.calls), calls_before_packet_checks)

    def run_review(self):
        return review.run_reviews(
            pr_number=9,
            expected_head="a" * 40,
            github=self.github,
            configs=self.configs,
            receipts_path=self.receipts,
            provider_opener=self.provider_open,
        )

    def test_native_output_budget_is_covered_by_reservation(self):
        result = self.run_review()
        for name in review.PROVIDERS:
            config = self.configs[name]
            output_cost = (
                self.requested_output_tokens[name] * config.output_micro_usd_per_million + 999_999
            ) // 1_000_000
            self.assertGreaterEqual(
                result["providers"][name]["receipt"]["reserved_micro_usd"], output_cost
            )

    def test_incomplete_review_retains_native_usage_without_replay(self):
        self.provider_incomplete = True
        with self.assertRaisesRegex(domain.AutomationError, "mistral_response_not_completed"):
            self.run_review()
        saved = json.loads(self.receipts.read_text())["providers"]["mistral"]
        self.assertEqual(saved["outcome"], "response_received_unvalidated")
        self.assertEqual(saved["completion_status"], "length")
        self.assertEqual(saved["receipt"]["actual_model"], MODEL)
        self.assertEqual(saved["receipt"]["request_id"], "chatcmpl-1")
        self.assertEqual(saved["receipt"]["actual_micro_usd"], 260)
        self.assertEqual(saved["receipt"]["usage"]["total_tokens"], 140)
        self.assertIn('"status":"reserved"', self.reviews[1]["body"])
        self.provider_incomplete = False
        with self.assertRaisesRegex(domain.Blocked, "pending_mistral_reservation"):
            self.run_review()
        self.assertEqual(len(self.calls), 2)

    def test_durable_reservations_reuse_complete_results_without_another_inference(self):
        result = self.run_review()
        self.assertEqual(len(self.calls), 2)
        self.assertTrue(all(row["outcome"] == "completed" for row in result["providers"].values()))
        self.assertEqual(result["providers"]["openai"]["receipt"]["actual_micro_usd"], 260)
        again = self.run_review()
        self.assertEqual(len(self.calls), 2)
        self.assertTrue(all(row["outcome"] == "reused" for row in again["providers"].values()))
        self.assertNotIn("provider_synthetic", self.receipts.read_text())

    def test_unknown_provider_outcome_blocks_replay_but_preserves_other_provider(self):
        self.provider_failure = True
        with self.assertRaises(domain.AutomationError):
            self.run_review()
        self.provider_failure = False
        with self.assertRaisesRegex(domain.AutomationError, "pending_openai_reservation"):
            self.run_review()
        self.assertEqual(len(self.calls), 2)
        self.assertEqual(
            json.loads(self.receipts.read_text())["providers"]["mistral"]["outcome"], "reused"
        )

    def test_lost_publication_and_head_changes_retain_cost_without_repeating_inference(self):
        self.post_failure = True
        with self.assertRaises(domain.AutomationError):
            self.run_review()
        self.post_failure = False
        self.run_review()
        self.assertEqual(len(self.calls), 2)
        self.pull["head"]["sha"] = "c" * 40
        with self.assertRaisesRegex(domain.AutomationError, "pr_head_mismatch"):
            self.run_review()
        self.assertEqual(len(self.calls), 2)

    def test_owner_only_manual_draft_flag_is_checked_before_credentials_or_network(self):
        self.pull["draft"] = True
        with self.assertRaises(domain.AutomationError):
            self.run_review()
        self.assertEqual(
            review.verify_pr_metadata(self.pull, 9, "a" * 40, allow_draft=True), "a" * 40
        )
        for env in (
            {},
            {
                "GITHUB_EVENT_NAME": "push",
                "GITHUB_ACTOR": "roswellien",
                "GITHUB_REPOSITORY": review.REPOSITORY,
            },
        ):
            with self.subTest(env=env):
                code = review.main(
                    ["--pr", "9", "--head", "a" * 40, "--allow-draft-canary"], env=env
                )
                self.assertEqual(code, 2)
        self.assertEqual(self.calls, [])
        env = {
            "GITHUB_EVENT_NAME": "workflow_dispatch",
            "GITHUB_ACTOR": "roswellien",
            "GITHUB_REPOSITORY": review.REPOSITORY,
            "GITHUB_TOKEN": "github_synthetic",
        }
        for name in review.PROVIDERS:
            prefix = name.upper()
            env.update(
                {
                    prefix + "_API_KEY": "provider_synthetic",
                    prefix + "_REVIEW_MODEL": MODEL,
                    prefix + "_INPUT_MICRO_USD_PER_MILLION": "1000000",
                    prefix + "_OUTPUT_MICRO_USD_PER_MILLION": "4000000",
                    prefix + "_MAX_REVIEW_MICRO_USD": "500000",
                }
            )
        code = review.main(
            [
                "--pr",
                "9",
                "--head",
                "a" * 40,
                "--allow-draft-canary",
                "--receipts-out",
                str(self.receipts),
            ],
            env=env,
            github_opener=self.github._open,
            provider_opener=self.provider_open,
        )
        self.assertEqual(code, 0)
        self.assertEqual(len(self.calls), 2)

    def _pull_for(self, files: list[dict], **overrides) -> dict:
        return {
            **self.pull,
            "changed_files": len(files),
            "additions": sum(f["additions"] for f in files),
            "deletions": sum(f["deletions"] for f in files),
            **overrides,
        }

    @staticmethod
    def _file(path: str, text: str = "x", status: str = "added", patch=None, adds=1, dels=0, **kw):
        return {
            "filename": path, "status": status, "additions": adds, "deletions": dels,
            "patch": f"@@ -0,0 +1,1 @@\n+{text}" if patch is None else patch, **kw,
        }

    def _plan(self, files: list[dict], *, batch: bool = True, **pull_kw):
        return review.prepare_review_packets(
            self._pull_for(files, **pull_kw), files, 10, batch=batch
        )

    @staticmethod
    def _cfg(name: str, in_rate: int = 1, out_rate: int = 1, cap: int | None = 375_000):
        return review.ProviderConfig(name, "provider_synthetic", MODEL, in_rate, out_rate, cap)

    def _assert_err(self, code: str, fn, exc=domain.AutomationError):
        with self.assertRaisesRegex(exc, code):
            fn()

    def _attempts(self) -> list[dict]:
        return json.loads(self.receipts.read_text())["providers"]["openai"]["attempts"]

    def test_single_v1_hash_preserved_and_batch_fingerprint_tracks_context(self):
        files = [self._file("src/a.py", status="modified", patch=PATCH)]
        pkt, digest, encoded, lines = review.build_review_packet(
            self.pull, files, 10, require_counts=True
        )
        core = {
            "repository": review.REPOSITORY, "pull_request": 9,
            "head_sha": "a" * 40, "base_sha": "b" * 40,
            "trusted_checks": {
                "workflow": review.CHECK_WORKFLOW_NAME, "run_id": 10, "conclusion": "success",
            },
            "untrusted_title": self.pull["title"], "untrusted_body": self.pull["body"],
            "changed_files": [
                {"path": "src/a.py", "status": "modified", "patch": "@@ -1,1 +1,2 @@\n1: x\n2:+added"}
            ],
        }
        self.assertEqual(digest, domain.fingerprint(core))
        self.assertEqual((pkt["version"], "batch" in pkt, lines), (1, False, {"src/a.py": frozenset({1, 2})}))
        single = self._plan(files, batch=False)
        self.assertEqual((single.mode, single.input_sha256, single.packets[0].encoded), ("single", digest, encoded))
        batched = self._plan(files, batch=True)
        self.assertEqual((batched.mode, batched.packets[0].packet["version"]), ("batched", review.BATCH_INPUT_VERSION))
        self.assertNotEqual(batched.input_sha256, digest)
        for mut, run_id in (
            ({"head": {**self.pull["head"], "sha": "c" * 40}}, 10),
            ({"base": {**self.pull["base"], "sha": "d" * 40}}, 10),
            ({}, 11), ({"title": "Changed title"}, 10), ({"body": "Changed body"}, 10),
        ):
            out = review.prepare_review_packets({**self.pull, **mut}, files, run_id, batch=True)
            self.assertNotEqual(out.input_sha256, batched.input_sha256)

    def test_batch_order_multibyte_sizes_and_boundaries(self):
        ordered = [
            self._file("src/c.py", "a" * 55_000),
            self._file("src/a.py", "b" * 55_000),
            self._file("src/b.py", "c" * 55_000),
        ]
        plan = self._plan(ordered)
        self.assertEqual(plan.input_sha256, self._plan(ordered).input_sha256)
        self.assertEqual([p.paths for p in plan.packets], [("src/c.py",), ("src/a.py",), ("src/b.py",)])
        for idx, pkt in enumerate(plan.packets, 1):
            self.assertEqual((pkt.packet["batch"]["index"], pkt.packet["batch"]["total"]), (idx, 3))
            self.assertEqual(set(pkt.line_map), set(pkt.paths))
            self.assertLessEqual(len(pkt.encoded), review.BATCH_TARGET_PACKET_BYTES)

        mplan = self._plan([self._file("src/m1.py", "€" * 20_000), self._file("src/m2.py", "€" * 20_000)])
        self.assertEqual(len(mplan.packets), 2)
        self.assertTrue(all(len(p.encoded) <= review.BATCH_TARGET_PACKET_BYTES for p in mplan.packets))

        pair = [self._file("src/p1.py"), self._file("src/p2.py")]
        pad = review.BATCH_TARGET_PACKET_BYTES - len(self._plan(pair).packets[0].encoded)
        exact = [self._file("src/p1.py", "x" * (1 + pad // 2)), self._file("src/p2.py", "x" * (1 + pad - pad // 2))]
        eplan = self._plan(exact)
        self.assertEqual((len(eplan.packets), len(eplan.packets[0].encoded)), (1, review.BATCH_TARGET_PACKET_BYTES))
        self.assertEqual(len(self._plan([exact[0], self._file("src/p2.py", "x" * (2 + pad - pad // 2))]).packets), 2)

        spad = review.MAX_PACKET_BYTES - len(self._plan([self._file("src/big.py")]).packets[0].encoded)
        self.assertEqual(len(self._plan([self._file("src/big.py", "x" * (1 + spad))]).packets[0].encoded), review.MAX_PACKET_BYTES)
        self._assert_err("review_packet_too_large", lambda: self._plan([self._file("src/big.py", "x" * (2 + spad))]))
        self._assert_err("review_batch_limit_exceeded", lambda: self._plan([self._file(f"src/f{i}.py", "z" * 60_000) for i in range(4)]))

    def test_packet_validation_duplicates_counts_removals_and_hunks(self):
        two = [self._file("src/a.py", "a"), self._file("src/b.py", "b")]
        plan = self._plan(two)
        _, prep = review._prepare_review_inputs(self._pull_for(two), two, 10, require_counts=True)
        self._assert_err("duplicate_batch_file", lambda: review._verify_batch_coverage(prep, (plan.packets[0], plan.packets[0])))
        self._assert_err("batch_coverage_mismatch", lambda: review._verify_batch_coverage(prep, ()))

        def rem(patch):
            return [self._file("src/old.py", status="removed", adds=0, dels=2, patch=patch)]

        def mod(patch):
            return [self._file("src/a.py", status="modified", patch=patch)]

        cases = [
            ([self._file("src/a.py", "a"), self._file("src/a.py", "b")], {}, True, "duplicate_changed_file"),
            (two, {"changed_files": 1}, False, "changed_file_count_mismatch"),
            ([{**two[0], "additions": 2}], {}, False, "patch_line_count_mismatch"),
            (two, {"additions": 99}, False, "pull_line_count_mismatch"),
            ([{**rem("")[0], "patch": None}], {}, False, "missing_file_patch"),
            (rem("@@ -1,2 +0,0 @@\n-one"), {}, False, "invalid_patch_hunk_length"),
            (mod("@@ bad @@\n+x"), {}, False, "invalid_patch_hunk"),
            (mod("@@ -0,0 +1,2 @@\n+one"), {}, False, "invalid_patch_hunk_length"),
            (mod("@@ -1,2 +1,1 @@\n-one\n+x"), {}, False, "invalid_patch_hunk_length"),
            ([self._file("src/a.py", status="renamed", patch=PATCH, previous_filename="src/a.py")], {}, False, "invalid_rename_source"),
        ]
        for fl, pkw, batch, code in cases:
            with self.subTest(code=code):
                self._assert_err(code, lambda fl=fl, b=batch, kw=pkw: self._plan(fl, batch=b, **kw))

        self.assertEqual(self._plan(rem("@@ -1,2 +0,0 @@\n-a\n-b")).packets[0].line_map, {"src/old.py": frozenset()})
        self.pull["additions"] = 99
        self._assert_err("pull_line_count_mismatch", self.run_review)
        self.assertEqual(self.calls, [])
        self.pull["additions"] = 1

    def test_batch_admission_budgets_payloads_and_rejections(self):
        small = [self._file("src/a.py", "ok")]
        uncapped = {n: self._cfg(n, 1_000_000, 4_000_000, None) for n in review.PROVIDERS}
        with fixture_http(lambda *_a: self.fail("unexpected network call")) as no_net:
            s_adm = review.prepare_and_admit_review(
                self._pull_for(small), small, 10, uncapped, provider_opener=lambda r, **kw: no_net(r)
            )
        self.assertEqual((s_adm.plan.mode, s_adm.providers["openai"].input_tokens), ("single", None))

        ordered = [self._file(f"src/f{i}.py", "a" * 55_000) for i in range(3)]
        jhdr = {"Content-Type": "application/json"}
        count_calls: list[dict] = []
        reply: dict = {"status": 200, "headers": jhdr, "seq": [1, 1, 1]}

        def count_server(method, path, payload, headers):
            self.assertEqual((method, path), ("POST", "/v1/responses/input_tokens"))
            self.assertEqual(headers["Authorization"], "Bearer provider_synthetic")
            count_calls.append(payload)
            if "body" in reply:
                return reply["status"], reply["headers"], reply["body"]
            tok = reply["seq"][len(count_calls) - 1]
            return reply["status"], reply["headers"], {"object": "response.input_tokens", "input_tokens": tok}

        with fixture_http(count_server) as opener:
            def admit(fl, cfgs):
                return review.prepare_and_admit_review(
                    self._pull_for(fl), fl, 10, cfgs, provider_opener=lambda r, **kw: opener(r)
                )

            low = {n: self._cfg(n, 1, 1, 3) for n in review.PROVIDERS}
            adm = admit(ordered, low)
            self.assertEqual(adm.plan.mode, "batched")
            self.assertEqual(adm.providers["openai"].output_tokens, (2731, 2731, 2730))
            self.assertEqual(adm.providers["mistral"].output_tokens, (10923, 10923, 10922))
            self.assertEqual([p["max_output_tokens"] for p in adm.providers["openai"].payloads], [2731, 2731, 2730])
            self.assertEqual([p["max_tokens"] for p in adm.providers["mistral"].payloads], [10923, 10923, 10922])
            for name in review.PROVIDERS:
                p_adm = adm.providers[name]
                self.assertEqual((p_adm.per_request_micro_usd, p_adm.total_micro_usd), ((1, 1, 1), 3))
            self.assertEqual(len(count_calls), 3)
            for sent, gen in zip(count_calls, adm.providers["openai"].payloads):
                self.assertEqual(sent, {k: gen[k] for k in ("model", "instructions", "input", "text")})

            u = 1_000_000
            m_exact = sum(
                review.estimate_cost_micro_usd(self._cfg("mistral", u, u, 375_000), len(p.encoded), tok)
                for p, tok in zip(adm.plan.packets, (10923, 10923, 10922))
            )
            exact = {"openai": self._cfg("openai", u, u, 375_000), "mistral": self._cfg("mistral", u, u, m_exact)}
            count_calls.clear()
            reply["seq"] = [122_270, 122_269, 122_269]
            e_adm = admit(ordered, exact)
            self.assertEqual((e_adm.providers["openai"].total_micro_usd, e_adm.providers["mistral"].total_micro_usd), (375_000, m_exact))

            count_calls.clear()
            m_low = {**exact, "mistral": self._cfg("mistral", u, u, m_exact - 1)}
            self._assert_err("mistral_estimated_cost_exceeds_cap", lambda: admit(ordered, m_low), domain.Blocked)
            self.assertEqual(count_calls, [])

            count_calls.clear()
            reply["seq"] = [122_271, 122_269, 122_269]
            self._assert_err("openai_estimated_cost_exceeds_cap", lambda: admit(ordered, exact), domain.Blocked)

            b_exc, e_exc, inv = domain.Blocked, domain.AutomationError, "invalid_integer"
            for who, kw, exc, code in (
                ("openai", {"cap": None}, b_exc, "missing_openai_batch_cap"),
                ("mistral", {"cap": None}, b_exc, "missing_mistral_batch_cap"),
                ("openai", {"cap": 375_001}, b_exc, "exceeds_ceiling"),
                ("openai", {"in_rate": 0}, e_exc, inv),
                ("mistral", {"in_rate": True}, e_exc, inv),
            ):
                count_calls.clear()
                with self.subTest(code=code):
                    changed = {**exact, who: self._cfg(who, **kw)}
                    self._assert_err(code, lambda cfg=changed: admit(ordered, cfg), exc)
                self.assertEqual(count_calls, [])

            ok = "response.input_tokens"
            for status, body, code in (
                (200, {"object": "x", "input_tokens": 5}, "input_tokens_response"),
                (200, {"object": ok}, inv),
                (200, {"object": ok, "input_tokens": 0}, inv),
                (200, {"object": ok, "input_tokens": True}, inv),
                (200, {"object": ok, "input_tokens": review.MAX_OPENAI_INPUT_TOKENS + 1}, inv),
                (302, {}, "api_review_http_302"),
                (500, {}, "api_review_http_500"),
            ):
                count_calls.clear()
                hdrs = {**jhdr, "Location": "https://attacker.invalid"} if status == 302 else jhdr
                reply.update(status=status, headers=hdrs, body=body)
                with self.subTest(code=code):
                    self._assert_err(code, lambda: admit(ordered, low))

            count_calls.clear()
            self._assert_err("provider_request_too_large", lambda: admit([self._file("src/q.py", '"' * 65_200)], low))
            self.assertEqual(count_calls, [])
        self.assertEqual(self.calls, [])

    def _batch_harness(self, *, configs=None, on_inf=None, timeout_at=None, put_status=200, seed=None):
        files = [
            self._file("src/f0.py", "é" * 30_000),
            self._file("src/f1.py", status="modified", patch="@@ -1,1 +1,2 @@\n ctx\n+secret_source_marker" + "b" * 55_000),
            self._file("src/f2.py", "c" * 55_000),
        ]
        self.files = files
        self.pull = self._pull_for(files)
        self.gh_state = st = { "run_id": 10, "reviews": list(seed or []), "counts": 0, "inf": [], "put_status": put_status, "posts": 0, "puts": 0}
        cfgs = configs or {n: self._cfg(n, 1_000_000, 1_000_000, 375_000) for n in review.PROVIDERS}
        jhdr = {"Content-Type": "application/json"}

        self.reviews = st["reviews"]

        def prov(_method, path, payload, _headers):
            hdr = {**jhdr, "X-Request-Id": "xrid-hdr"}
            if path == "/v1/responses/input_tokens":
                st["counts"] += 1
                return 200, hdr, {"object": "response.input_tokens", "input_tokens": 10_000}
            is_o = path == "/v1/responses"
            name = "openai" if is_o else "mistral"
            idx = st["inf"].count(name) + 1
            st["inf"].append(name)
            fpath = json.loads(payload["input"] if is_o else payload["messages"][1]["content"])["changed_files"][0]["path"]
            out_txt = json.dumps({"summary": f"batch-{idx}-summary", "findings": [{
                "path": fpath, "line": 2 if fpath == "src/f1.py" else 1,
                "severity": "warning", "title": f"issue-{idx}", "body": "finding_body_marker",
            }]})
            resp = _openai_response() if is_o else _mistral_response()
            resp["id"] = f"{'resp' if is_o else 'chatcmpl'}-{idx}"
            if is_o:
                resp["output"][0]["content"][0]["text"] = out_txt
            else:
                resp["choices"][0]["message"]["content"] = out_txt
            if on_inf is not None:
                override = on_inf(name, idx, resp, st)
                if override is not None:
                    return override
            return 200, hdr, resp

        prov_open = self.stack.enter_context(fixture_http(prov))
        port = self.github

        def wrapped(req, **kw):
            if timeout_at and req.selector == "/v1/responses" and st["inf"].count("openai") + 1 == timeout_at:
                st["inf"].append("openai")
                raise TimeoutError("simulated")
            return prov_open(req)

        def run():
            return review.run_reviews(
                pr_number=9, expected_head="a" * 40, github=port, configs=cfgs,
                receipts_path=self.receipts, provider_opener=wrapped,
            )

        return run, st, port, cfgs

    def test_batch_three_by_two_success_replay_non_ascii_and_redaction(self):
        run, st, port, _ = self._batch_harness()
        res = run()
        self.assertEqual((res["mode"], st["counts"], st["posts"], st["puts"]), ("batched", 3, 2, 2))
        self.assertEqual(st["inf"], ["openai"] * 3 + ["mistral"] * 3)
        for idx, name in enumerate(review.PROVIDERS):
            info = res["providers"][name]
            rcpt = info["receipt"]
            self.assertEqual(info["outcome"], "completed")
            self.assertEqual(rcpt["request_id"], "resp-3" if name == "openai" else "chatcmpl-3")
            self.assertEqual(rcpt["usage"], {"input_tokens": 300, "output_tokens": 120, "total_tokens": 420})
            self.assertEqual((rcpt["actual_micro_usd"], rcpt["batch"]["per_request_actual_micro_usd"]), (420, [140, 140, 140]))
            self.assertEqual(rcpt["batch"]["coverage"], [["src/f0.py"], ["src/f1.py"], ["src/f2.py"]])
            body = st["reviews"][idx]["body"]
            self.assertIn("- Last request ID:", body)
            for a, b in (("**Batch 1/3:**", "**Batch 2/3:**"), ("**Batch 2/3:**", "**Batch 3/3:**"), ("`src/f0.py:1`", "`src/f1.py:2`"), ("`src/f1.py:2`", "`src/f2.py:1`")):
                self.assertLess(body.index(a), body.index(b))

        saved = self.receipts.read_text(encoding="utf-8")
        for secret in ("provider_synthetic", "secret_source_marker", "finding_body_marker"):
            self.assertNotIn(secret, saved)

        reused = run()
        self.assertEqual(len(st["inf"]), 6)
        self.assertTrue(all(row["outcome"] == "reused" for row in reused["providers"].values()))

        port.update_review_body(9, 1, "a" * 40, "€" * 30_000)
        self._assert_err("review_body_too_large", lambda: port.update_review_body(9, 1, "a" * 40, "x" * 60_001))

    def test_batch_failure_modes_drift_incomplete_timeout_and_partial_spend(self):
        bad_cite = json.dumps(
            {"summary": "s", "findings": [{**REVIEW["findings"][0], "path": "src/f1.py", "line": 2}]}
        )
        tight = {"openai": self._cfg("openai", 1_000_000, 1_000_000, 50_000), "mistral": self._cfg("mistral", 1, 1, 50_000)}
        big_u = {"input_tokens": 25_000, "output_tokens": 100, "total_tokens": 25_100}
        b_exc, e_exc = domain.Blocked, domain.AutomationError

        def on_o(target, fn):
            return lambda n, i, r, s: fn(r, s) if (n, i) == ("openai", target) else None

        cases = [
            ("out_of_group", {"on_inf": on_o(1, lambda r, _s: r["output"][0]["content"][0].__setitem__("text", bad_cite))}, e_exc, "finding_path_not_in_diff", 1, True),
            ("dup_id", {"on_inf": on_o(2, lambda r, _s: r.__setitem__("id", "resp-1"))}, e_exc, "openai_duplicate_request_id", 2, False),
            ("model_drift", {"on_inf": on_o(2, lambda r, _s: r.__setitem__("model", f"{MODEL}-2"))}, e_exc, "openai_inconsistent_model", 2, False),
            ("mid_drift", {"on_inf": on_o(1, lambda _r, s: s.__setitem__("run_id", 11))}, b_exc, "bootstrap_check_run_changed", 1, False),
            ("incomplete", {"on_inf": on_o(2, lambda r, _s: r.__setitem__("status", "incomplete"))}, e_exc, "openai_response_not_completed", 2, True),
            ("timeout", {"timeout_at": 2}, e_exc, "api_review_outcome_unknown", 2, False),
            ("share", {"on_inf": on_o(1, lambda r, _s: r.update(usage=big_u))}, b_exc, "openai_batch_overrun", 1, True),
            ("overrun", {"configs": tight, "on_inf": on_o(1, lambda r, _s: r.__setitem__("usage", big_u))}, b_exc, "openai_batch_overrun", 1, False),
        ]
        for label, hkw, exc, code, calls, check_replay in cases:
            with self.subTest(case=label):
                run, st, _, _ = self._batch_harness(**hkw)
                self._assert_err(code, run, exc)
                self.assertEqual(st["inf"], ["openai"] * calls)
                if label == "out_of_group":
                    self.assertEqual(self._attempts()[0]["actual_micro_usd"], 140)
                elif label == "incomplete":
                    att = self._attempts()[1]
                    self.assertEqual((att["completion_status"], att["actual_micro_usd"]), ("incomplete", 140))
                elif label == "timeout":
                    self.assertEqual(self._attempts()[1]["status"], "unknown_spend")
                if check_replay:
                    self._assert_err("pending_openai_reservation", run, b_exc)
                    self.assertEqual(st["inf"], ["openai"] * calls)

    def test_unconfirmed_reviews(self):
        row = {"id": 1, "user": {"login": "github-actions[bot]"}, "state": "COMMENTED",
               "commit_id": "a" * 40, "body": "expected"}
        for key in row:
            self.assertRaises(domain.AutomationError, review._confirm_review,
                              {**row, key: None}, "a" * 40, "expected")
        self.run_review()
        self.reviews[0]["commit_id"] = "b" * 40
        self.assertRaises(domain.Blocked, self.run_review)
        self.assertEqual(len(self.calls), 2)

    def test_batch_lost_publication_legacy_cross_mode_and_ambiguous_markers(self):
        run, st, _, cfgs = self._batch_harness(put_status=503)
        self._assert_err("github_http_503", run)
        self.assertEqual(st["inf"], ["openai"] * 3)
        st["put_status"] = 200
        res = run()
        self.assertEqual((res["providers"]["openai"]["outcome"], res["providers"]["mistral"]["outcome"]), ("reused", "completed"))
        self.assertEqual(st["inf"], ["openai"] * 3 + ["mistral"] * 3)

        legacy = review.build_receipt_record(
            provider="openai", pr_number=9, head_sha="a" * 40, base_sha="b" * 40,
            input_sha256="1" * 64, config=cfgs["openai"], reserved_micro_usd=100,
            status="completed", actual_model=MODEL, request_id="resp-legacy",
            usage={"input_tokens": 10, "output_tokens": 10, "total_tokens": 20}, actual_micro_usd=20,
        )
        legacy_body = review.format_review_body(legacy, review.ReviewOutput("ok", ()))
        tampered = st["reviews"][0]["body"].replace(
            '"per_request_actual_micro_usd":[140,140,140]',
            '"per_request_actual_micro_usd":[139,140,141]',
        )
        for body, code in (
            (legacy_body, "conflicting_openai_reservation"),
            (legacy_body + "\n" + legacy_body, "ambiguous_openai_reservation_marker"),
            (tampered, "corrupt_openai_reservation_marker"),
            (st["reviews"][0]["body"].replace("src/f1.py", "src/other.py"), "corrupt_openai_reservation_marker"),
        ):
            run_c, st_c, _, _ = self._batch_harness(
                seed=[{**st["reviews"][0], "body": body}]
            )
            with self.subTest(code=code):
                self._assert_err(code, run_c, domain.Blocked)
            self.assertEqual(st_c["inf"], [])


if __name__ == "__main__":
    unittest.main()
