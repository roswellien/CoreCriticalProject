"""Asset-free checks for source packaging, configured paths and Studio boundaries."""

import hashlib
import http.client
import http.server
import importlib.util
import json
import re
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "games/mw3/mod-tools"))
from editor import config
from editor.core.map_pack import MapPackBuilder, MapPackProject, pack_directory
import run_studio


def load_release_module(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / f"tools/release/{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


builder = load_release_module("build_mod_tools")
setup = load_release_module("setup_mod_tools")


class InstallerBundleTests(unittest.TestCase):
    launcher = ROOT / "tools/mw3-remaster-launcher"

    def read(self, name):
        return (self.launcher / name).read_text(encoding="utf-8")

    def inno_sections(self, **options):
        """Select compile-time branches; leave source/flag checks to the caller."""
        selected = []
        stack = []
        active = True
        for line in self.read("installer.iss").splitlines():
            directive = re.match(r"#(ifdef|ifndef) (\w+)", line)
            if directive:
                kind, name = directive.groups()
                condition = bool(options.get(name, False))
                if kind == "ifndef":
                    condition = not condition
                stack.append((active, condition))
                active = active and condition
            elif line.startswith("#elif defined("):
                parent, previous = stack[-1]
                condition = not previous and bool(options.get(line[14:-1], False))
                stack[-1] = (parent, previous or condition)
                active = parent and condition
            elif line == "#else":
                parent, previous = stack[-1]
                active = parent and not previous
                stack[-1] = (parent, True)
            elif line == "#endif":
                active = stack.pop()[0]
            elif active:
                selected.append(line)
        self.assertEqual(stack, [])
        sections = {}
        section = ""
        for line in selected:
            if re.fullmatch(r"\[\w+\]", line):
                section = line
            else:
                sections.setdefault(section, []).append(line)
        return {name: "\n".join(lines) for name, lines in sections.items()}

    def test_inno_owned_cleanup_and_required_payloads(self):
        for studio in (False, True):
            for runtime_only in (False, True):
                with self.subTest(studio=studio, runtime_only=runtime_only):
                    sections = self.inno_sections(IncludeModStudio=studio,
                        NativePreviewUpgradeOnly=runtime_only, NativePreviewIncluded=runtime_only,
                        WindowsSigning=True, ModToolsWheelInclude=True)
                    for section in ("[InstallDelete]", "[UninstallDelete]"):
                        cleanup = sections.get(section, "")
                        self.assertNotIn("ModStudio", cleanup)
                        self.assertNotIn("ModTools", cleanup)
                        self.assertNotIn("Studio-backup-", cleanup)
                        entries = "\n".join(line for line in cleanup.splitlines() if line.startswith("Type:"))
                        self.assertNotRegex(entries, r"(?i)(packs|projects|settings|PlannerPython)")
                    code = sections["[Code]"]
                    self.assertEqual("Studio-backup-" in code, not runtime_only)
                    if not runtime_only:
                        self.assertIn("MoveFileExW(ModStudioDir, BackupModStudioDir, 0)", code)
                        self.assertIn("MoveFileExW(ModToolsDir, BackupModToolsDir, 0)", code)
                        self.assertIn("MoveFileExW(BackupModStudioDir, ModStudioDir, 0)", code)
                        self.assertNotIn("DelTree(", code)
                    link = r'Type: files; Name: "{group}\Core Critical Mod Studio.lnk"'
                    self.assertEqual(link in sections.get("[InstallDelete]", ""),
                                     not studio and not runtime_only)
                    files = sections["[Files]"]
                    wildcard = next(line for line in files.splitlines()
                                    if line.startswith('Source: "{#PublishDirectory}\\*"'))
                    exclusions = re.search(r'#define ModStudioExcludes "([^"]+)"', files).group(1)
                    self.assertIn("{#ModStudioExcludes}", wildcard)
                    if studio:
                        for payload in (r"Tools\PlannerPython\python.exe",
                                        r"Tools\ModTools\games\mw3\mod-tools\studio_bridge.py",
                                        r"Tools\ModTools\tools-version.json"):
                            self.assertIn(f'Source: "{{#PublishDirectory}}\\{payload}"', files)
                            self.assertIn("," + payload, exclusions)
                        for payload in (r"ModStudio\hostfxr.dll", r"ModStudio\Core Critical Mod Studio.exe",
                                        r"Tools\ModTools\site-packages\*"):
                            self.assertIn("," + payload, exclusions)
                        self.assertIn("#include ModToolsWheelInclude", files)
                    else:
                        self.assertEqual(exclusions, r",ModStudio\*,Tools\ModTools\*")
                        self.assertNotIn('Source: "{#PublishDirectory}\\ModStudio\\', files)
                        self.assertNotIn('Source: "{#PublishDirectory}\\Tools\\ModTools\\', files)
                    self.assertNotRegex(wildcard, r"(?i)Flags:[^\n]*\bsign(once|check)?\b")
                    self.assertIn("SignedUninstaller=yes", sections["[Setup]"])
        self.assertRegex(self.read("installer.iss"),
                         r"(?s)#ifndef ModToolsWheelInclude\s+#error")

    def test_studio_receipts_require_actual_matching_booleans(self):
        shell = shutil.which("pwsh") or shutil.which("powershell.exe")
        if not shell:
            self.skipTest("PowerShell is unavailable")
        helpers = str(self.launcher / "native_preview_helpers.ps1").replace("'", "''")
        with tempfile.TemporaryDirectory() as temporary:
            script = Path(temporary) / "receipts.ps1"
            script.write_text(f". '{helpers}'\n" + r"""
$ErrorActionPreference = 'Stop'
foreach ($expected in @($true, $false)) {
    foreach ($studio in @($true, $false, 'true', 'false', 0, 1, $null)) {
        foreach ($tools in @($true, $false, 'true', 'false', 0, 1, $null)) {
            $receipt = [pscustomobject]@{ mod_studio_included=$studio; mod_tools_included=$tools }
            $accepted = $true
            try { Assert-InstallerStudioReceipt -Receipt $receipt -IncludeModStudio $expected }
            catch { $accepted = $false }
            $valid = $studio -is [bool] -and $tools -is [bool] -and $studio -eq $expected -and $tools -eq $expected
            if ($accepted -ne $valid) { throw "Wrong receipt admission for $expected / $studio / $tools" }
        }
    }
    foreach ($receipt in @([pscustomobject]@{}, [pscustomobject]@{mod_studio_included=$expected}, $null)) {
        $accepted = $true
        try { Assert-InstallerStudioReceipt -Receipt $receipt -IncludeModStudio $expected }
        catch { $accepted = $false }
        if ($accepted) { throw 'Missing receipt fields accepted' }
    }
}
""", encoding="utf-8")
            result = subprocess.run([shell, "-NoProfile", "-NonInteractive", "-File", str(script)],
                                    capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_installer_option_combinations_refuse_before_output(self):
        shell = shutil.which("pwsh") or shutil.which("powershell.exe")
        if not shell:
            self.skipTest("PowerShell is unavailable")
        installer = str(self.launcher / "build_installer.ps1").replace("'", "''")
        cases = [
            ("ordinary", "", "Select an installed Inno Setup"),
            ("omitted", "IncludeModStudio=$false;", "Select an installed Inno Setup"),
            ("runtime-default", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;",
             "Select an installed Inno Setup"),
            ("runtime-omitted", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;IncludeModStudio=$false;",
             "Select an installed Inno Setup"),
            ("runtime-explicit", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;IncludeModStudio=$true;",
             "Cannot combine"),
            ("wheel-without-studio", "IncludeModStudio=$false;PillowWheel='unused';",
             "Supply -IncludeModStudio"),
        ]
        with tempfile.TemporaryDirectory() as temporary:
            for name, options, expected in cases:
                with self.subTest(name=name):
                    output = Path(temporary) / name
                    script = Path(temporary) / "options.ps1"
                    escaped_output = str(output).replace("'", "''")
                    script.write_text(f"""
$ErrorActionPreference = 'Stop'
$arguments = @{{Compiler='missing-compiler.exe';OutputDirectory='{escaped_output}';{options}}}
try {{ & '{installer}' @arguments; throw 'Unexpected installer success' }}
catch {{ Write-Output $_.Exception.Message }}
""", encoding="utf-8")
                    result = subprocess.run([shell, "-NoProfile", "-NonInteractive", "-File", str(script)],
                                            capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    self.assertIn(expected, result.stdout)
                    self.assertFalse(output.exists())


class ReleaseToolsTests(unittest.TestCase):
    def test_package_exact_inventory_and_reproducibility(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            first = builder.build(output / "first")
            second = builder.build(output / "second")
            self.assertEqual(first.read_bytes(), second.read_bytes())
            with zipfile.ZipFile(first) as package:
                names = set(package.namelist())
                manifest = json.loads(builder.MANIFEST.read_text())
                self.assertEqual(names, set(manifest["files"]) | {"PACKAGE-CONTENTS.json"})
                self.assertFalse(any(name.startswith(("local/", "MW3/", "reports/", "mods/"))
                                     or name.endswith((".exe", ".dll", ".zbd", "game_assets_3d.json"))
                                     for name in names))
                for entry in json.loads(package.read("PACKAGE-CONTENTS.json"))["files"]:
                    self.assertEqual(hashlib.sha256(package.read(entry["path"])).hexdigest(), entry["sha256"])
            with self.assertRaisesRegex(ValueError, "already exist"):
                builder.build(output / "first")

    def test_bundled_pack_checker_has_every_schema_it_reads(self):
        # check_pack.py ships in the bundle and reads these schemas at check time; a missing
        # one would make the bundled checker refuse valid packs.
        root = Path(__file__).resolve().parents[1]
        source = (root / "tools/packs/check_pack.py").read_text(encoding="utf-8")
        schemas = set(re.findall(r'"(docs/packs/schemas/[a-z0-9-]+\.schema\.json)"', source))
        self.assertTrue(schemas)
        bundled = set(json.loads(builder.MANIFEST.read_text())["files"])
        self.assertEqual(schemas - bundled, set())

    def test_package_rejects_path_escape_and_duplicates(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "a.py").write_text("# authored fixture\n")
            for files in (["../outside"], ["C:/outside"], ["a.py", "a.py"], ["missing.py"]):
                manifest = root / "files.json"
                manifest.write_text(json.dumps({"schema_version": 1, "files": files}))
                with self.assertRaises(ValueError):
                    builder.package_entries(root, manifest)

    def test_settings_are_local_and_explicit(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            settings = root / "settings.json"
            with patch.dict(os.environ, {"MW34_MOD_TOOLS_CONFIG": str(settings)}):
                self.assertEqual(config.load_settings(), {})
                setup.write_settings(settings, {"schema_version": 1, "game_root": str(root / "owned game"),
                                                "mech3ax_dir": str(root / "tools")})
                # Windows runners may supply an 8.3 temporary path. The API
                # returns resolved paths, so compare the same canonical form.
                self.assertEqual(config.game_directory(), (root / "owned game").resolve())
                self.assertEqual(config.tool_directory(), (root / "tools").resolve())
                settings.write_text('{"schema_version":99}')
                with self.assertRaisesRegex(ValueError, "Unsupported"):
                    config.load_settings()

    def test_setup_rejects_unknown_converter_without_executing_it(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            (root / "zbd").mkdir()
            for file in ("reader.zbd", "rimage.zbd"):
                (root / "zbd" / file).write_bytes(b"authored fixture only")
            (root / "unzbd.exe").write_bytes(b"never execute this fixture")
            with self.assertRaisesRegex(ValueError, "does not match"):
                setup.validate_inputs(root, root)

    def test_pack_validation_precedes_writes(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            for pack_id in ("../escape", "nested/path", "x&echo", "", "a" * 65, "é"):
                with self.assertRaises(ValueError):
                    pack_directory(root, pack_id)
            self.assertEqual(
                pack_directory(root, "authored-map_1"), (root / "authored-map_1").resolve()
            )
            pack_builder = MapPackBuilder(packs_root=root / "packs", game_root=root / "game")
            project = MapPackProject("safe_id", "A title & a command")
            project.lighting.strength = "1 & command"
            with self.assertRaisesRegex(ValueError, "finite numbers"):
                pack_builder.build(project)
            self.assertFalse((root / "packs/safe_id").exists())
            project.base_operation = "../../escape"
            with self.assertRaisesRegex(ValueError, "base operation"):
                pack_builder.build(project)


class StudioBoundaryTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root_patch = patch.object(run_studio, "PROJECT_ROOT", Path(self.temporary.name))
        self.root_patch.start()
        self.server = http.server.HTTPServer(("127.0.0.1", 0), run_studio.StudioRequestHandler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
        self.root_patch.stop()
        self.temporary.cleanup()

    def request(self, path, body=None, headers=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.server.server_port, timeout=3)
        try:
            connection.request("POST" if body is not None else "GET", path, body=body,
                               headers=headers or {})
            response = connection.getresponse()
            return response.status, response.read(), dict(response.getheaders())
        finally:
            connection.close()

    def test_local_preview_still_serves(self):
        status, body, headers = self.request("/api/list-packs")
        self.assertEqual(status, 200)
        self.assertEqual(json.loads(body)["packs"], [])
        self.assertNotIn("Access-Control-Allow-Origin", headers)
        self.assertEqual(self.request("/")[0], 200)

    def test_cross_origin_host_body_and_traversal_are_rejected(self):
        self.assertEqual(self.request("/", headers={"Host": "untrusted.example"})[0], 403)
        json_headers = {"Content-Type": "application/json"}
        headers = {**json_headers, "Origin": "https://untrusted.example"}
        self.assertEqual(self.request("/api/export-pack", "{}", headers)[0], 403)
        self.assertEqual(self.request("/api/export-pack", "{}")[0], 415)
        self.assertEqual(self.request("/api/export-pack", "[]", json_headers)[0], 400)
        self.assertEqual(self.request("/api/export-pack", "{", json_headers)[0], 400)
        self.assertEqual(self.request("/api/export-pack", "", {**json_headers, "Content-Length": "1048577"})[0], 400)
        with patch.object(run_studio.subprocess, "Popen") as launch:
            self.assertEqual(self.request("/api/launch-map", '{"pack_id":"../escape"}', json_headers)[0], 400)
            launch.assert_not_called()


if __name__ == "__main__":
    unittest.main()
