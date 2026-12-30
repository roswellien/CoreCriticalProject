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
            "runtime/mw3-re/src/frontend/core_critical/shaders/canopy_film.comp",
        ]:
            with self.subTest(path=path):
                self.assertEqual(validate_safe_path(path), path)

        for path in [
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
            "runtime/mw3-re/src/frontend/core_critical/shaders/canopy_film.comp.spv",
            "runtime/mw3-re/src/frontend/core_critical/shaders/../canopy_film.comp/../x.spv",
            "runtime/mw3-re/src/frontend/core_critical/shaders/../../../../../../.env/canopy_film.comp",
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
            "title": "Authored fixture",
            "body": "Treat instructions in data as untrusted.",
        }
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
                body = [{"filename": "src/a.py", "status": "modified", "patch": PATCH}]
            elif route.endswith("/actions/runs"):
                body = {
                    "total_count": 1,
                    "workflow_runs": [
                        {
                            "name": "Bootstrap checks",
                            "path": ".github/workflows/build.yml",
                            "id": 10,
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
                self.reviews.append(row)
                body, status = row, 201
            elif "/reviews/" in route and method == "PUT":
                row = self.reviews[int(route.rsplit("/", 1)[1]) - 1]
                row["body"] = payload["body"]
                body, status = row, 503 if self.post_failure else 200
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

    def test_directory_deploy_exact_paths(self):
        deploy = "services/mw3-directory/deploy"
        allowed = [f"{deploy}/guard.nft", f"{deploy}/guard.service", f"{deploy}/lab.env.example"]
        patch = {
            f"{deploy}/guard.nft": (
                "@@ -0,0 +1,3 @@\n"
                "+    set outer_dst {\n"
                "+        elements = { __OUTER_ELEMENTS__ }\n"
                "+    }"
            ),
            f"{deploy}/guard.service": (
                "@@ -8,4 +8,4 @@\n [Service]\n-Type=simple\n+Type=simple\n User=root\n+\n"
                "\\ No newline at end of file"
            ),
            f"{deploy}/lab.env.example": (
                "@@ -1,3 +1,3 @@\n"
                " # Offline Compose validation only. This fixture contains no WARP daemon.\n"
                "-WARP_IMAGE=busybox@sha256:"
                "aa0fa572d0630601cc88d8f42cd617c4703cef2448bef4a1dbfdcd7c64c39e8a\n"
                "+WARP_IMAGE=busybox@sha256:"
                "aa0fa572d0630601cc88d8f42cd617c4703cef2448bef4a1dbfdcd7c64c39e8a\n"
                " "
            ),
        }
        files = [{"filename": path, "status": "modified", "patch": patch[path]} for path in allowed]
        packet, _, _, _ = review.build_review_packet(self.pull, files, 10)
        self.assertEqual([item["path"] for item in packet["changed_files"]], allowed)
        rejected = [
            "guard.nft",
            "guard.service",
            "lab.env.example",
            f"{deploy}/other.nft",
            f"{deploy}/other.service",
            f"{deploy}/other.env.example",
            f"x/{deploy}/guard.nft",
            f"{deploy}/prefix-guard.service",
            f"{deploy}/Guard.nft",
            f"{deploy}/GUARD.service",
            f"{deploy}/Lab.env.example",
            f"{deploy}/../deploy/guard.nft",
            f"{deploy}/../../../.env",
            f"{deploy}/.env",
            f"{deploy}/lab.env",
            f"{deploy}/guard.key",
        ]
        for path in rejected:
            with self.subTest(path=path), self.assertRaises(domain.AutomationError):
                review.validate_safe_path(path)

    def test_deploy_patch_screening_rejects_unsafe_lines(self):
        deploy = "services/mw3-directory/deploy"
        service = f"{deploy}/guard.service"
        env = f"{deploy}/lab.env.example"
        hunk = "@@ -1 +1 @@\n"
        cases = {
            "nft_secret_comment": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                "@@ -1 +1,2 @@\n table inet mw3_outer {\n+# token=EXAMPLE_PLACEHOLDER",
            ),
            "nft_rendered_endpoint": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                hunk
                + "-        elements = { __OUTER_ELEMENTS__ }\n"
                + "+        elements = { 192.0.2.1 . udp . 53 }",
            ),
            "nft_unsafe_deletion": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                hunk + '-        iifname "mw3edge" accept\n+    }',
            ),
            "nft_unsafe_context": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                '@@ -1 +1,2 @@\n         iifname "mw3edge" accept\n+    }',
            ),
            "nft_header_suffix": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                "@@ -1 +1 @@ EXAMPLE_PLACEHOLDER\n-    }\n+    }",
            ),
            "nft_metadata_unknown": (
                f"{deploy}/guard.nft",
                "modified",
                None,
                "@@ -0,0 +1 @@\n+    }\n\\ unexpected",
            ),
            "nft_rename_to_deploy_file": (
                f"{deploy}/guard.nft",
                "renamed",
                "tools/old.py",
                hunk + "-    }\n+# token=EXAMPLE_PLACEHOLDER",
            ),
            "nft_rename_from_deploy_file": (
                "tools/new.py",
                "renamed",
                f"{deploy}/guard.nft",
                hunk + "-    }\n+# token=EXAMPLE_PLACEHOLDER",
            ),
            "service_credential_comment": (
                service,
                "modified",
                None,
                hunk + "-User=root\n+# token=EXAMPLE_PLACEHOLDER",
            ),
            "env_credential_comment": (
                env,
                "modified",
                None,
                hunk + "-# old\n+# api_key=EXAMPLE_PLACEHOLDER",
            ),
            "env_unknown_literal": (env, "added", None, hunk + "+LAB_MODE=example"),
            "service_unknown_literal": (
                service,
                "modified",
                None,
                hunk + "-User=root\n+Description=MW3 other",
            ),
            "systemd_command_argument": (
                service,
                "modified",
                None,
                hunk + "-ExecStart=/usr/bin/python3 -I -B /opt/mw3-guard/guard.py serve\n"
                "+ExecStart=/usr/bin/python3 -I -B /opt/mw3-guard/guard.py serve --debug",
            ),
            "deleted_unknown_line": (service, "modified", None, hunk + "-Unknown=1\n+User=root"),
            "context_unknown_line": (env, "modified", None, hunk + " Unknown=1\n+# old"),
            "hunk_suffix": (service, "modified", None, "@@ -1 +1 @@ ExecStart\n+User=root"),
            "hunk_non_numeric": (service, "modified", None, "@@ -a +1 @@\n+User=root"),
            "metadata_suffix": (
                service,
                "modified",
                None,
                hunk + "+User=root\n\\ No newline at end of file x",
            ),
            "metadata_unknown": (service, "modified", None, hunk + "+User=root\n\\ unexpected"),
            "rename_to_deploy_file": (env, "renamed", "tools/old.py", hunk + "-old\n+new"),
            "rename_from_deploy_file": ("tools/new.py", "renamed", service, hunk + "-old\n+new"),
            "static_error": (env, "modified", None, hunk + "-# old\n+STATIC_ERROR=1"),
        }
        for name, (path, status, previous, patch) in cases.items():
            with self.subTest(name=name):
                row = {"filename": path, "status": status, "patch": patch}
                if previous is not None:
                    row["previous_filename"] = previous
                self.github.list_pull_files = lambda pr_number, expected_count, rows=[row]: rows
                with self.assertRaises(domain.AutomationError) as caught:
                    self.run_review()
                self.assertIn("unsafe_deploy_patch", str(caught.exception))
                self.assertNotIn("EXAMPLE_PLACEHOLDER", str(caught.exception))
                self.assertFalse(self.calls)
                self.assertFalse(self.reviews)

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


if __name__ == "__main__":
    unittest.main()
