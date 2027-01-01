"""Asset-free checks for source packaging, configured paths and Studio boundaries."""

import copy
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

from donor_schema_instances import contract_instances, require_instance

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

    def test_release_defaults_signing_order_and_receipt_forwarding(self):
        installer = self.read("build_installer.ps1")
        wrapper = self.read("build_launcher_release.ps1")
        for source in (installer, wrapper):
            self.assertRegex(source, r"\[switch\]\$IncludeModStudio\s*=\s*\$true")
        self.assertIn("$PSBoundParameters.ContainsKey('IncludeModStudio')", installer)
        self.assertRegex(installer, r"if \(\$NativePreviewDirectory -or \$PlannerPythonArchive -or \$IncludeModStudio\)")
        self.assertLess(installer.index("[Net.SecurityProtocolType]::Tls12", installer.index("$pythonRoot =")),
                        installer.index("Invoke-WebRequest 'https://www.python.org"))
        self.assertIn("Assert-LauncherPublishUnchanged", installer)
        self.assertIn("-AllowedNewPrefix 'ModStudio/'", installer)
        for source in (installer, wrapper, self.read("build_ccupdate.ps1")):
            self.assertIn("mod_studio_included", source)
            self.assertIn("mod_tools_included", source)
        for option in ("IncludeModStudio", "PlannerPythonArchive", "PillowWheel", "NumPyWheel"):
            self.assertRegex(wrapper, rf"{option}\s*=\s*\${option}")
        self.assertNotIn("-Encoding utf8NoBOM", wrapper)
        self.assertIn("[Text.UTF8Encoding]::new($false)", wrapper)
        self.assertLess(wrapper.index("Assert-InstallerStudioReceipt"),
                        wrapper.index("'build_ccupdate.ps1'"))
        self.assertGreaterEqual(wrapper.count("Assert-InstallerStudioReceipt"), 2)

    def test_installer_and_release_scripts_loop_over_pinned_wheels(self):
        installer = self.read("build_installer.ps1")
        wrapper = self.read("build_launcher_release.ps1")
        helpers = self.read("native_preview_helpers.ps1")
        # The old single-wheel helpers are gone; one loop stages every pin.
        self.assertNotIn("Get-PillowPin", installer + wrapper)
        self.assertNotIn("Resolve-PillowWheel", installer + wrapper)
        self.assertIn("function Get-PinnedWheels", installer)
        self.assertIn("function Resolve-PinnedWheel", installer)
        self.assertIn("function Stage-ModToolsWheels", installer)
        self.assertIn("[string]$NumPyWheel = ''", installer)
        self.assertIn("[string]$NumPyWheel = ''", wrapper)
        self.assertIn("NumPyWheel=$NumPyWheel", wrapper)
        # tools-version.json records every staged wheel, not only Pillow.
        self.assertIn('${key}_wheel_sha256', installer)
        self.assertIn('${key}_version', installer)
        # Signing, the Inno include and the final inventory checks accept arrays.
        self.assertIn("-WheelInventory $wheelInventories.ToArray()", installer)
        self.assertIn("Assert-WheelLicenseFiles", installer)
        self.assertIn("function Assert-WheelLicenseFiles", helpers)
        # PE rules refuse anything but normal wheel binaries, by name.
        self.assertIn("executable by name", helpers)
        self.assertIn("Unexpected PE file location", helpers)
        # The installed bundle is smoke-tested without the checkout.
        self.assertIn("numpy.arange", installer)
        self.assertIn("Image.new", installer)
        self.assertIn("-I -B $bridgeScript version", installer)

    def test_mod_tools_wheels_test_is_registered_and_packaged_checks_cover_notices(self):
        cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("add_test(NAME mod_tools_wheels", cmake)
        self.assertIn("test_mod_tools_wheels.py", cmake)
        self.assertIn("add_test(NAME release_and_mod_tools", cmake)
        self.assertTrue((ROOT / "tests/test_mod_tools_wheels.py").is_file())
        bridge = (ROOT / "games/mw3/mod-tools/studio_bridge.py").read_text(encoding="utf-8")
        self.assertIn('"numpy": _numpy_version()', bridge)
        for notices in (
            ROOT / "tools/mw3-remaster-launcher/THIRD-PARTY-NOTICES.txt",
            ROOT / "tools/core-critical-mod-studio/THIRD-PARTY-NOTICES.txt",
        ):
            text = notices.read_text(encoding="utf-8")
            self.assertIn("Pillow 12.3.0", text)
            self.assertIn("NumPy 2.3.5", text)
            self.assertIn("BSD-3-Clause", text)
            # The bundled OpenBLAS/LAPACK/GCC licence texts ship inside the wheel.
            self.assertIn("OpenBLAS", text)
            self.assertIn("LAPACK", text)
            self.assertIn("LICENSE", text)
        requirements = (ROOT / "tools/release/mod-tools-requirements.txt").read_text(
            encoding="utf-8")
        self.assertIn("numpy==2.3.5", requirements)
        self.assertIn("BSD-3-Clause", requirements)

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
            ("numpy-wheel-without-studio", "IncludeModStudio=$false;NumPyWheel='unused';",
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

    def test_release_receipt_consumers_reject_missing_malformed_and_mismatched_receipts(self):
        # build_ccupdate.ps1 checks the installer with Get-AuthenticodeSignature, which only
        # exists in PowerShell on Windows.
        if sys.platform != "win32":
            self.skipTest("Authenticode signature checks need Windows")
        shell = shutil.which("pwsh") or shutil.which("powershell.exe")
        if not shell:
            self.skipTest("PowerShell is unavailable")
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            escaped_launcher = str(self.launcher).replace("'", "''")
            escaped_root = str(root).replace("'", "''")
            script = root / "consumers.ps1"
            script.write_text(f"$launcher = '{escaped_launcher}'\n$root = '{escaped_root}'\n" + r"""
$ErrorActionPreference = 'Stop'
. (Join-Path $launcher 'native_preview_helpers.ps1')
# Execute the production receipt reader without release signing/key side effects.
$tokens = $null
$errors = $null
$ast = [Management.Automation.Language.Parser]::ParseFile((Join-Path $launcher 'build_launcher_release.ps1'), [ref]$tokens, [ref]$errors)
$function = $ast.Find({ param($node) $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Assert-ReleaseInstallerReceipt' }, $true)
if ($null -eq $function) { throw 'Missing release receipt reader' }
Invoke-Expression $function.Extent.Text
$Version = '1.2.3'
$setup = Join-Path $root 'corecriticalinstaller-1.2.3.exe'
[IO.File]::WriteAllText($setup, 'authored non-executable installer fixture')
$hash = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant()
$receiptPath = Join-Path $root 'installer-build.json'
foreach ($IncludeModStudio in @($true, $false)) {
    foreach ($native in @($true, $false)) {
        foreach ($mutation in @('valid', 'missing', 'malformed', 'state', 'tools', 'version', 'hash', 'bytes', 'native', 'signed')) {
            $receipt = [ordered]@{ mod_studio_included=$IncludeModStudio;mod_tools_included=$IncludeModStudio;windows_signed=$true
                native_preview_included=$native;native_preview_upgrade_only=$false;source_preparation_included=$false
                version=$Version;setup_sha256=$hash;setup_filename=[IO.Path]::GetFileName($setup);setup_bytes=(Get-Item -LiteralPath $setup).Length }
            switch ($mutation) {
                'state' { $receipt.mod_studio_included = -not $IncludeModStudio }
                'tools' { $receipt.mod_tools_included = 'true' }
                'version' { $receipt.version = '1.2.4' }
                'hash' { $receipt.setup_sha256 = '0' * 64 }
                'bytes' { $receipt.setup_bytes++ }
                'native' { $receipt.native_preview_included = -not $native }
                'signed' { $receipt.windows_signed = 'true' }
            }
            $receipt | ConvertTo-Json | Set-Content -LiteralPath $receiptPath
            if ($mutation -eq 'missing') { Remove-Item -LiteralPath $receiptPath }
            if ($mutation -eq 'malformed') { Set-Content -LiteralPath $receiptPath -Value '{' }
            $accepted = $true
            try { $null = Assert-ReleaseInstallerReceipt -Directory $root -NativeIncluded $native }
            catch { $accepted = $false }
            if ($accepted -ne ($mutation -eq 'valid')) { throw "Release receipt accepted wrong case $mutation" }
        }
    }
}
# Run the actual update builder up to its signature gate with an unsigned fixture.
# Reaching that gate proves receipt admission; no wrapping/signing can occur.
foreach ($case in @('included', 'omitted', 'mismatch', 'missing', 'string', 'runtime',
    'runtime-explicit', 'runtime-native-string', 'runtime-upgrade-string', 'preparation-string',
    'preparation-false-string', 'signed-string')) {
    $runtime = $case.StartsWith('runtime')
    $included = -not $runtime -and $case -ne 'omitted'
    $receipt = @{mod_studio_included=$included;mod_tools_included=$included;windows_signed=$true
        native_preview_included=$runtime;native_preview_upgrade_only=$runtime;source_preparation_included=$false
        native_preview_source_commit=('a' * 40);kind='mw3-re-in-place-update';version=$Version;setup_sha256=$hash}
    if ($case -eq 'mismatch') { $receipt.mod_tools_included = $false }
    if ($case -eq 'missing') { $receipt.Remove('mod_tools_included') }
    if ($case -eq 'string') { $receipt.mod_tools_included = 'true' }
    if ($case -eq 'runtime-native-string') { $receipt.native_preview_included = 'true' }
    if ($case -eq 'runtime-upgrade-string') { $receipt.native_preview_upgrade_only = 'true' }
    if ($case -eq 'preparation-string') { $receipt.source_preparation_included = 'true' }
    if ($case -eq 'preparation-false-string') { $receipt.source_preparation_included = 'false' }
    if ($case -eq 'signed-string') { $receipt.windows_signed = 'true' }
    $receipt | ConvertTo-Json | Set-Content -LiteralPath $receiptPath
    $arguments = @{Installer=$setup;InstallerReceipt=$receiptPath;Version=$Version;Sequence=1;SigningKey='unused';KeyId='unused';OutputDirectory=(Join-Path $root ($case + '-out'))}
    if ($case -eq 'omitted') { $arguments.IncludeModStudio = $false }
    if ($case -eq 'runtime-explicit') { $arguments.IncludeModStudio = $true }
    $message = ''
    try { & (Join-Path $launcher 'build_ccupdate.ps1') @arguments }
    catch { $message = $_.Exception.Message }
    $expected = if ($case -eq 'runtime-explicit') { 'runtime-only update cannot include' }
        elseif ($case -in @('mismatch', 'missing', 'string')) { 'does not match requested Studio state' }
        elseif ($case.EndsWith('-string')) { 'matching signed launcher-only or in-place MW3-RE' }
        else { 'valid timestamped Windows signature' }
    if (-not $message.Contains($expected)) { throw "Wrong update receipt rejection for ${case}: $message" }
    if (Test-Path -LiteralPath $arguments.OutputDirectory) { throw 'Update wrote output before validation' }
}
# Qualify the actual wrapping/manifest writer too. Only the signature/key operation
# is stubbed, in a disposable copy; no signing service or network is used.
$copy = Join-Path $root 'scripts'
New-Item -ItemType Directory -Path $copy | Out-Null
foreach ($name in @('build_ccupdate.ps1', 'native_preview_helpers.ps1')) {
    Copy-Item -LiteralPath (Join-Path $launcher $name) -Destination (Join-Path $copy $name)
}
[IO.File]::WriteAllText((Join-Path $copy 'sign_runtime_update.ps1'), @'
param($Manifest, $SigningKey, $KeyId, $OutputFile)
if ($SigningKey -ne 'unused' -or $KeyId -ne 'unused') { throw 'Unexpected test key' }
[IO.File]::WriteAllText($OutputFile, 'authored envelope fixture')
'@)
function Get-AuthenticodeSignature {
    param($LiteralPath)
    # Compare file contents, not path text: the temp folder can arrive as an 8.3 short
    # path on one side and a long path on the other.
    if ((Get-FileHash -LiteralPath $LiteralPath -Algorithm SHA256).Hash.ToLowerInvariant() -cne $hash) { throw 'Signature seam used outside the authored fixture' }
    [pscustomobject]@{Status='Valid';TimeStamperCertificate=$true}
}
foreach ($expected in @($true, $false)) {
    $receipt = @{mod_studio_included=$expected;mod_tools_included=$expected;windows_signed=$true
        native_preview_included=$false;native_preview_upgrade_only=$false;source_preparation_included=$false
        version=$Version;setup_sha256=$hash}
    $receipt | ConvertTo-Json | Set-Content -LiteralPath $receiptPath
    $out = Join-Path $root ('wrapped-' + $expected)
    & (Join-Path $copy 'build_ccupdate.ps1') -Installer $setup -InstallerReceipt $receiptPath -Version $Version -Sequence 1 -SigningKey unused -KeyId unused -OutputDirectory $out -IncludeModStudio:$expected
    $manifestFile = Join-Path $out '1.2.3.manifest.json'
    $manifestBytes = [IO.File]::ReadAllBytes($manifestFile)
    if ($manifestBytes.Length -ge 3 -and $manifestBytes[0] -eq 0xEF -and $manifestBytes[1] -eq 0xBB -and $manifestBytes[2] -eq 0xBF) { throw 'Update manifest has a UTF-8 BOM' }
    $manifest = [Text.Encoding]::UTF8.GetString($manifestBytes) | ConvertFrom-Json
    if ($manifest.installer.sha256 -cne $hash -or $manifest.package_sha256 -cne (Get-FileHash -LiteralPath (Join-Path $out '1.2.3.zip')).Hash.ToLowerInvariant()) { throw 'Update manifest pins differ' }
    $zip = [IO.Compression.ZipFile]::OpenRead((Join-Path $out '1.2.3.zip'))
    try {
        if ($zip.Entries.Count -ne 1 -or $zip.Entries[0].FullName -cne 'CoreCriticalSetup.exe') { throw 'Unexpected update ZIP inventory' }
        $stream = $zip.Entries[0].Open()
        $sha = [Security.Cryptography.SHA256]::Create()
        try { $insideHash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
        finally { $sha.Dispose(); $stream.Dispose() }
        if ($insideHash -cne $hash) { throw 'Update ZIP changed installer bytes' }
    } finally { $zip.Dispose() }
    if (-not (Test-Path -LiteralPath (Join-Path $out '1.2.3.ccupdate'))) { throw 'Envelope fixture was not written' }
}
""", encoding="utf-8")
            result = subprocess.run([shell, "-NoProfile", "-NonInteractive", "-File", str(script)],
                                    capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class ReleaseToolsTests(unittest.TestCase):
    donor_schema_names = (
        "donor-import", "donor-skeleton", "donor-fit", "donor-fit-report", "mw3-controller",
        "donor-provenance", "donor-loadout", "stock-summary", "stock-inventory-input",
        "stock-inventory", "prepare-export-report", "donor-import-request",
        "mw3-read-controller-request", "donor-fit-request", "prepare-export-request",
        "donor-import-engine-gates",
    )

    def test_donor_closure_module_inventory(self):
        inventory = json.loads((ROOT / "tools/release/mod-tools-files.json").read_text())["files"]
        for name in ("donor_definition.py", "donor_closure.py", "donor_provenance.py",
                     "donor_prepare_export.py", "donor_data/effects/eject.json",
                     "donor_data/effects/eject.flt.json"):
            self.assertIn("games/mw3/mod-tools/" + name, inventory)

    def test_donor_schema_inventory_and_closed_contracts(self):
        bundled = json.loads(builder.MANIFEST.read_text(encoding="utf-8"))["files"]

        def check_contract(node, schema, path):
            if not isinstance(node, dict):
                return
            if "$ref" in node:
                self.assertIn(node["$ref"].removeprefix("#/$defs/"), schema["$defs"], path)
            if node.get("type") == "object":
                self.assertIn("additionalProperties", node, path)
                if node["additionalProperties"] is not False:
                    # Dynamic collections use unique JSON keys as stable IDs; their
                    # values are still closed records and their size is bounded.
                    self.assertIsInstance(node["additionalProperties"], dict, path)
                    self.assertIn("propertyNames", node, path)
                    self.assertIn("maxProperties", node, path)
            if node.get("type") == "array":
                self.assertIn("items", node, path)
                self.assertIn("maxItems", node, path)
            if node.get("type") in ("number", "integer") and "const" not in node:
                self.assertTrue("minimum" in node or "exclusiveMinimum" in node, path)
                self.assertIn("maximum", node, path)
            for key, child in node.items():
                if isinstance(child, dict):
                    check_contract(child, schema, f"{path}/{key}")
                elif isinstance(child, list):
                    for index, value in enumerate(child):
                        check_contract(value, schema, f"{path}/{key}/{index}")

        for name in self.donor_schema_names:
            with self.subTest(schema=name):
                path = f"docs/packs/schemas/{name}-v1.schema.json"
                self.assertEqual(bundled.count(path), 1)
                schema = json.loads((ROOT / path).read_text(encoding="utf-8"))
                self.assertEqual(schema["$schema"], "https://json-schema.org/draft/2020-12/schema")
                self.assertIs(schema["additionalProperties"], False)
                self.assertIn("version", schema["required"])
                self.assertEqual(schema["properties"]["version"], {"type": "integer", "const": 1})
                check_contract(schema, schema, name)

    def test_donor_request_and_inventory_fields(self):
        def schema(name):
            path = ROOT / f"docs/packs/schemas/{name}-v1.schema.json"
            return json.loads(path.read_text(encoding="utf-8"))

        requests = {
            "donor-import-request": {"version", "source_kind", "input", "output"},
            "mw3-read-controller-request": {"version", "motion_donor", "output"},
            "donor-fit-request": {"version", "import", "summary", "settings", "output"},
            "prepare-export-request": {"version", "project", "source", "summary", "definition",
                                       "loadout", "settings", "conversion", "normal_recipe",
                                       "markers", "engine_mode", "output"},
            "stock-inventory-input": {"version", "roster", "model", "omissions"},
        }
        for name, fields in requests.items():
            with self.subTest(schema=name):
                contract = schema(name)
                self.assertEqual(set(contract["properties"]), fields)
                self.assertEqual(set(contract["required"]), fields)
                self.assertNotIn("runtime", contract["properties"])
                self.assertNotIn("install", contract["properties"])
                self.assertNotIn("blender", contract["properties"])
        prepare = schema("prepare-export-request")
        for name in ("source", "normal_recipe", "markers"):
            self.assertEqual(prepare["properties"][name]["anyOf"],
                             [{"$ref": "#/$defs/absolute_path"}, {"type": "null"}])
        omissions = schema("stock-inventory-input")["properties"]["omissions"]
        self.assertEqual(omissions["maxItems"], 2)
        self.assertTrue(omissions["uniqueItems"])
        self.assertEqual(omissions["items"]["enum"], ["narc_visual", "chassis_voice"])

    def test_donor_schema_identity_and_path_boundaries(self):
        cases = {
            "model": (["orion", "my_mech2"], ["Mech", "mech-name", "../mech", "a" * 16]),
            "sha256": (["0" * 64, "abcdef01" * 8], ["0" * 63, "A" * 64, "z" * 64]),
            "relative_path": (["donor/import-001/exterior.glb", "textures/paint.png"],
                              ["../paint.png", "textures/../paint.png", "/paint.png",
                               "C:/paint.png", r"textures\paint.png", "a//paint.png"]),
            "absolute_path": (["D:/Art/mech.glb", "/home/modder/mech.glb"],
                              ["mech.glb", "../mech.glb", "D:/../mech.glb",
                               "//server/share/mech.glb", r"\\server\share\mech.glb"]),
        }
        definitions = {}
        for name in self.donor_schema_names:
            path = ROOT / f"docs/packs/schemas/{name}-v1.schema.json"
            for key, value in json.loads(path.read_text(encoding="utf-8")).get("$defs", {}).items():
                if key in definitions:
                    self.assertEqual(value, definitions[key], f"Inconsistent shared {key} in {name}")
                definitions[key] = value
        for name, (valid, invalid) in cases.items():
            pattern = definitions[name]["pattern"]
            for text in valid:
                with self.subTest(definition=name, valid=text):
                    self.assertIsNotNone(re.search(pattern, text))
            for text in invalid:
                with self.subTest(definition=name, invalid=text):
                    self.assertIsNone(re.search(pattern, text))

    @staticmethod
    def donor_schema(name):
        return json.loads((ROOT / f"docs/packs/schemas/{name}-v1.schema.json").read_text())

    def test_donor_schema_instances_accept_positive_and_reject_negative_records(self):
        instances = contract_instances(ROOT)
        self.assertEqual(set(instances), set(self.donor_schema_names))
        for name, instance in instances.items():
            with self.subTest(schema=name):
                schema = self.donor_schema(name)
                require_instance(instance, schema)
                for invalid in (dict(instance, version=2), dict(instance, unexpected=True),
                                {key: value for key, value in instance.items() if key != "version"}):
                    with self.assertRaises(AssertionError):
                        require_instance(invalid, schema)
                if "model" in schema.get("$defs", {}):
                    for model in ("soil", "icon", "INVALID", "../mech"):
                        with self.assertRaises(AssertionError):
                            require_instance(model, schema["$defs"]["model"], schema)

    def test_donor_controller_native_nodes_and_populated_models(self):
        controller = contract_instances(ROOT)["mw3-controller"]
        schema = self.donor_schema("mw3-controller")
        self.assertGreater(len(controller["models"]), 0)
        require_instance(controller, schema)
        node_contract = schema["properties"]["nodes"]["items"]
        node = controller["nodes"][0]
        matrix = {f"r{row}{column}": int(row == column) for row in range(4) for column in range(3)}
        for transform in ("Initial", {"Matrix": matrix},
                          {"RotateTranslateScale": dict(rotate={"x": 0, "y": 0, "z": 0},
                           translate={"x": 0, "y": 0, "z": 0}, scale={"x": 1, "y": 1, "z": 1}, original=matrix)}):
            candidate = copy.deepcopy(node)
            candidate.update(name="a" * 35, flags={"can_modify": True, "bbox_model": True},
                             zone_id=-128, area_partition={"x": -1, "z": 2147483647},
                             data_ptr=0xDEFA0175, update_flags=4294967295,
                             parent_array_ptr=4294967295, child_array_ptr=4294967295,
                             field192=-2147483648, field196=2147483647, field200=-1, field204=-1)
            candidate["data"]["Object3d"].update(transform=transform, color={"r": 255, "g": 0, "b": 128}, signs=4294967295)
            require_instance(candidate, node_contract, schema)
        for changes in ({"flags": {"unknown": True}}, {"flags": {"active": 1}},
                        {"zone_id": 128}, {"zone_id": -129}, {"parent_indices": [0, 1]},
                        {"area_partition": 1}, {"data_ptr": 4294967296}, {"data_ptr": -1},
                        {"field192": -2147483649}, {"name": "a" * 36}):
            with self.subTest(invalid=changes), self.assertRaises(AssertionError):
                require_instance(dict(node, **changes), node_contract, schema)
        model = controller["models"][0]
        model_contract = schema["properties"]["models"]["items"]
        require_instance(model, model_contract, schema)
        for changes in ({"model_type": "Unknown"}, {"parent_count": -1},
                        {"vertices_ptr": 4294967296}, {"extra": True}):
            with self.subTest(invalid=changes), self.assertRaises(AssertionError):
                require_instance(dict(model, **changes), model_contract, schema)
        polygon_contract = schema["$defs"]["native_polygon"]
        polygon = model["polygons"][0]
        for changes in ({"priority": 51}, {"materials": []}, {"zone_set": [128]},
                        {"flags": {"unknown": True}}, {"vertex_indices": [-1]}):
            with self.subTest(invalid=changes), self.assertRaises(AssertionError):
                require_instance(dict(polygon, **changes), polygon_contract, schema)

    def test_donor_inventory_lookup_case(self):
        schema = self.donor_schema("stock-inventory")
        evidence = dict(path="effects/ExplodeLarge", sha256="a" * 64, bytes=12, lookup_name="ExplodeLarge")
        resource = dict(kind="effect", name="explodelarge", source="stock", worlds=["world0"], evidence=[evidence])
        require_instance(resource, schema["$defs"]["resource"], schema)
        for invalid in (dict(resource, name="ExplodeLarge"), dict(resource, name="x" * 64),
                        dict(resource, evidence=[dict(evidence, extra=True)])):
            with self.assertRaises(AssertionError):
                require_instance(invalid, schema["$defs"]["resource"], schema)

    def test_donor_archive_sizes(self):
        instances = contract_instances(ROOT)
        large = dict(path="Content/Paks/MW5.pak", sha256="a" * 64, bytes=40 * 1024**3)
        for name, fields in (("donor-provenance", ("inputs", "containers", "indices")),
                             ("stock-summary", ("stock_inputs", "containers")),
                             ("stock-inventory", ("stock_inputs",)),
                             ("prepare-export-report", ("stock_inputs",))):
            schema = self.donor_schema(name)
            for field in fields:
                with self.subTest(schema=name, field=field):
                    instance = dict(instances[name], **{field: {"archive": large}})
                    require_instance(instance, schema)
                    instance[field]["archive"] = dict(large, bytes=9007199254740992)
                    with self.assertRaises(AssertionError):
                        require_instance(instance, schema)
            bounded_file = schema["$defs"]["file"]
            with self.assertRaises(AssertionError):
                require_instance(large, bounded_file, schema)

    def test_donor_basis_pairs_and_import_identity_settings(self):
        instances = contract_instances(ROOT)
        for name in ("donor-import", "donor-skeleton", "donor-fit-report", "mw3-controller"):
            schema = self.donor_schema(name)
            basis = instances[name]["basis"]
            invalid_pairs = [("-Z", "+Z"), ("unverified", "+Z")]
            if name in ("donor-import", "donor-skeleton"):
                for forward in ("+X", "unverified"):
                    require_instance(dict(basis, forward=forward, up="+Y"), schema["$defs"]["donor_basis"], schema)
            else:
                invalid_pairs.append(("+X", "+Y"))
            for forward, up in invalid_pairs:
                with self.subTest(schema=name, forward=forward, up=up), self.assertRaises(AssertionError):
                    definition = schema["$defs"].get("native_basis", schema["$defs"].get("donor_basis", schema["$defs"].get("basis")))
                    require_instance(dict(basis, forward=forward, up=up), definition, schema)
        imported = copy.deepcopy(instances["donor-import"])
        imported.update(source_kind="mw5", identity=dict(game="mw5", build="fixture-build", edition=None),
                        containers={"pak": dict(path="Content/Paks/base.pak", sha256="b" * 64, bytes=1024**3)},
                        indices={}, members={"mesh": dict(path="Mechs/Body", sha256="c" * 64, bytes=12, container="pak", index=None)},
                        import_settings=dict(plain_color=[0.2, 0.4, 0.6], uv_generation="box", settings_sha256="d" * 64))
        schema = self.donor_schema("donor-import")
        require_instance(imported, schema)
        for changes in ({"settings_sha256": "bad"}, {"plain_color": [0, 0, 2]}, {"extra": True}):
            invalid = copy.deepcopy(imported)
            invalid["import_settings"].update(changes)
            with self.assertRaises(AssertionError):
                require_instance(invalid, schema)
        invalid = copy.deepcopy(imported)
        invalid["identity"]["build"] = ""
        with self.assertRaises(AssertionError):
            require_instance(invalid, schema)
    def test_donor_provenance_member_without_separate_index(self):
        provenance = contract_instances(ROOT)["donor-provenance"]
        provenance["members"] = {"mesh": dict(path="Body", sha256="a" * 64, bytes=12,
                                              container="pak", index=None)}
        require_instance(provenance, self.donor_schema("donor-provenance"))
        provenance["members"]["mesh"]["index"] = "invalid:index"
        with self.assertRaises(AssertionError):
            require_instance(provenance, self.donor_schema("donor-provenance"))

    def test_engine_gates_metadata_is_packaged_valid_and_null_until_assigned(self):
        import donor_engine_gates

        bundled = json.loads(builder.MANIFEST.read_text(encoding="utf-8"))["files"]
        for path in (
            "tools/release/donor-import-engine-gates.json",
            "docs/packs/schemas/donor-import-engine-gates-v1.schema.json",
            "games/mw3/mod-tools/donor_engine_gates.py",
        ):
            self.assertEqual(bundled.count(path), 1, path)
        schema = self.donor_schema("donor-import-engine-gates")
        gates = donor_engine_gates.load_gates()
        require_instance(gates, schema)
        # Both first releases ship null: the release maintainer assigns them.
        self.assertIsNone(gates["first_release"]["stock_shares_v1"])
        self.assertIsNone(gates["first_release"]["cockpit_visual_v1"])
        # The reserved development value is forbidden as an assigned release.
        forged = copy.deepcopy(gates)
        forged["first_release"]["stock_shares_v1"] = "0.0.0"
        with self.assertRaises(AssertionError):
            require_instance(forged, schema)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "gates.json"
            path.write_text(json.dumps(forged), encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "never an assigned release"):
                donor_engine_gates.load_gates(path)
        # Release mode refuses while a needed gate is null; development mode is 0.0.0.
        for feature in ("stock_shares_v1", "cockpit_visual_v1"):
            with self.subTest(gate=feature), self.assertRaisesRegex(ValueError, "null"):
                donor_engine_gates.release_minimum({feature})
        self.assertEqual(donor_engine_gates.development_minimum(), "0.0.0")
        assigned = copy.deepcopy(gates)
        assigned["first_release"] = {"stock_shares_v1": "1.2.0", "cockpit_visual_v1": "1.10.0"}
        # Integer-component comparison: 1.10.0 is later than 1.2.0.
        self.assertEqual(
            donor_engine_gates.release_minimum({"stock_shares_v1", "cockpit_visual_v1"}, assigned),
            "1.10.0",
        )
        self.assertEqual(donor_engine_gates.compare_versions("1.10.0", "1.9.0"), 1)
        self.assertEqual(donor_engine_gates.compare_versions("1.9.0", "1.10.0"), -1)
        self.assertEqual(donor_engine_gates.parse_version("1.10.0"), (1, 10, 0))
        for bad in ("1.0", "1.0.0.0", "0.0.0-dev", "v1.0.0", "", "1.2.x"):
            with self.subTest(version=bad), self.assertRaises(ValueError):
                donor_engine_gates.parse_version(bad)
        with self.assertRaisesRegex(ValueError, "unknown engine gates"):
            donor_engine_gates.release_minimum({"not_a_gate"}, assigned)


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
                self.assertIn("games/mw3/mod-tools/studio_bridge.py", names)
                self.assertIn("games/mw3/mod-tools/studio_bridge_mech.py", names)
                self.assertIn("games/mw3/mod-tools/studio_bridge_donor.py", names)
                for donor_file in (
                    "games/mw3/mod-tools/donor_import.py",
                    "games/mw3/mod-tools/donor_file_import.py",
                    "games/mw3/mod-tools/donor_fit.py",
                    "games/mw3/mod-tools/donor_gaits.py",
                    "games/mw3/mod-tools/donor_movement_ranges.py",
                    "games/mw3/mod-tools/donor_gait_check.py",
                    "games/mw3/mod-tools/donor_gait_strip.py",
                    "games/mw3/mod-tools/donor_lod.py",
                    "games/mw3/mod-tools/donor_lod_blender.py",
                    "games/mw3/mod-tools/donor_data/joints/canonical-v1.json",
                    "games/mw3/mod-tools/donor_data/joints/file-v1.json",
                    "games/mw3/mod-tools/donor_data/joints/mw5-v1.json",
                    "games/mw3/mod-tools/donor_data/presets/default-v1.json",
                    "games/mw3/mod-tools/donor_data/presets/mw5-v1.json",
                    "games/mw3/mod-tools/donor_mw5_import.py",
                    "games/mw3/mod-tools/donor_blend_scan.py",
                    "games/mw3/mod-tools/donor_blender_import.py",
                ):
                    self.assertIn(donor_file, names)
                self.assertIn("games/mw3/mod-tools/mw3_donor.py", names)
                # P11 packages the native-base builder chain and the shared
                # fixed-layout controller reader (the firepoint reader factors
                # its helpers into mech_controller_io but ships itself too).
                for base_file in (
                    "games/mw3/mod-tools/mech_controller_io.py",
                    "games/mw3/mod-tools/build_mech_base.py",
                    "games/mw3/mod-tools/mech_base_simplify.py",
                    "games/mw3/mod-tools/muzzle-marker-studio/build_firepoint_pack.py",
                    "games/mw3/mod-tools/donor_bases.py",
                ):
                    self.assertIn(base_file, names)
                # P13 packages the normal bake and the cockpit conversion chain,
                # including the launcher's shared normal_materials module.
                for surfaces_file in (
                    "games/mw3/mod-tools/prepare_mech_normals.py",
                    "games/mw3/mod-tools/convert_mech_cockpit.py",
                    "games/mw3/mod-tools/mech_model_converter/cockpit.py",
                    "games/mw3/mod-tools/mech_model_converter/cockpit_base.py",
                    "games/mw3/mod-tools/donor_surfaces.py",
                    "games/mw3/mod-tools/donor_cockpit.py",
                    "tools/remaster-launcher/normal_materials.py",
                ):
                    self.assertIn(surfaces_file, names)
                for name in self.donor_schema_names:
                    self.assertIn(f"docs/packs/schemas/{name}-v1.schema.json", names)
                self.assertFalse(any(name.startswith(("local/", "MW3/", "reports/", "mods/"))
                                     or name.endswith((".exe", ".dll", ".zbd", "game_assets_3d.json"))
                                     for name in names))
                for entry in json.loads(package.read("PACKAGE-CONTENTS.json"))["files"]:
                    self.assertEqual(hashlib.sha256(package.read(entry["path"])).hexdigest(), entry["sha256"])
                installed = output / "installed"
                package.extractall(installed)
            environment = dict(os.environ)
            environment.pop("CORE_CRITICAL_STUDIO_DONOR_IMPORT", None)
            bridge = installed / "games/mw3/mod-tools/studio_bridge.py"
            # Guarded when off; when enabled, actually import an authored fixture outside the checkout.
            disabled_result = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "donor-import", "--request",
                 str(output / "missing-request.json")], cwd=output, env=environment,
                capture_output=True, text=True, timeout=15)
            self.assertEqual(disabled_result.returncode, 1, disabled_result.stdout + disabled_result.stderr)
            self.assertEqual(len(disabled_result.stdout.splitlines()), 1)
            disabled_payload = json.loads(disabled_result.stdout)
            self.assertIs(disabled_payload["ok"], False)
            self.assertEqual(disabled_payload["context"], "donor-import")
            self.assertIn("disabled", disabled_payload["message"])

            environment["CORE_CRITICAL_STUDIO_DONOR_IMPORT"] = "1"
            preparation_import = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "prepare-export", "--request",
                 str(output / "missing-prepare-request.json"), "--runtime", str(output / "runtime.exe"),
                 "--install", str(output / "stock")], cwd=output, env=environment,
                capture_output=True, text=True, timeout=15)
            self.assertEqual(preparation_import.returncode, 1, preparation_import.stdout + preparation_import.stderr)
            preparation_payload = json.loads(preparation_import.stdout)
            self.assertEqual(preparation_payload["context"], "prepare-export")
            self.assertIn("missing-prepare-request.json", preparation_payload["message"])
            fixture_src = ROOT / "tests/fixtures/donor-import/files/islands.stl"
            donor_out = output / "donor-run-001"
            req_path = output / "donor-request.json"
            req_path.write_text(json.dumps({
                "version": 1,
                "source_kind": "file",
                "input": str(fixture_src),
                "output": str(donor_out),
            }), encoding="utf-8")
            import_result = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "donor-import", "--request",
                 str(req_path), "--plain-color", "0.4,0.5,0.6", "--uv-generation", "box"],
                cwd=output, env=environment, capture_output=True, text=True, timeout=30)
            self.assertEqual(import_result.returncode, 0, import_result.stdout + import_result.stderr)
            self.assertEqual(len(import_result.stdout.splitlines()), 1)
            import_payload = json.loads(import_result.stdout)
            self.assertIs(import_payload["ok"], True)
            self.assertTrue(Path(import_payload["import"]).is_file())
            self.assertTrue(Path(import_payload["exterior"]).is_file())

            # Also exercise the packaged MW5 neutral import adapter on an authored GLB + neutral.json.
            import struct
            mw5_neutral_dir = output / "mw5-neutral"
            mw5_neutral_dir.mkdir()
            pos_bytes = struct.pack("<9f", 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0)
            norm_bytes = struct.pack("<9f", 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0)
            uv_bytes = struct.pack("<6f", 0.0, 0.0, 1.0, 0.0, 0.0, 1.0)
            idx_bytes = struct.pack("<3H", 0, 1, 2) + b"\x00\x00"
            bin_chunk = pos_bytes + norm_bytes + uv_bytes + idx_bytes
            gltf_doc = {
                "asset": {"version": "2.0", "generator": "test_release_tools"},
                "scene": 0,
                "scenes": [{"name": "authored_chassis", "nodes": [0]}],
                "nodes": [{"name": "body_mesh", "mesh": 0}],
                "meshes": [{"name": "body_mesh", "primitives": [{
                    "attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2},
                    "indices": 3,
                    "material": 0,
                }]}],
                "materials": [{"name": "mat_hull", "pbrMetallicRoughness": {"baseColorFactor": [0.5, 0.5, 0.5, 1.0]}}],
                "accessors": [
                    {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
                    {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3"},
                    {"bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC2"},
                    {"bufferView": 3, "componentType": 5123, "count": 3, "type": "SCALAR"},
                ],
                "bufferViews": [
                    {"buffer": 0, "byteOffset": 0, "byteLength": 36, "target": 34962},
                    {"buffer": 0, "byteOffset": 36, "byteLength": 36, "target": 34962},
                    {"buffer": 0, "byteOffset": 72, "byteLength": 24, "target": 34962},
                    {"buffer": 0, "byteOffset": 96, "byteLength": 6, "target": 34963},
                ],
                "buffers": [{"byteLength": len(bin_chunk)}],
            }
            json_chunk = json.dumps(gltf_doc, separators=(",", ":")).encode("utf-8")
            json_chunk += b" " * ((4 - (len(json_chunk) % 4)) % 4)
            glb_bytes = (
                struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(json_chunk) + 8 + len(bin_chunk))
                + struct.pack("<II", len(json_chunk), 0x4E4F534A) + json_chunk
                + struct.pack("<II", len(bin_chunk), 0x004E4942) + bin_chunk
            )
            ext_glb_path = mw5_neutral_dir / "exterior.glb"
            ext_glb_path.write_bytes(glb_bytes)
            neutral_path = mw5_neutral_dir / "neutral.json"
            neutral_path.write_text(json.dumps({
                "version": 1,
                "identity": {"game": "mw5", "build": "4.26.2 | generic_chassis/variant_a | " + "a" * 64, "edition": None},
                "exterior": {"path": "exterior.glb", "sha256": hashlib.sha256(glb_bytes).hexdigest(), "bytes": len(glb_bytes)},
                "cockpit": None,
                "indices": {"pak_000_primary": {"path": "Content/Paks/authored.pak#primary", "sha256": "b" * 64, "bytes": 64}},
                "members": {"member_0001": {"path": "Game/Mechs/Authored/Body.uasset", "sha256": "c" * 64, "bytes": 128, "container": "pak_000", "index": "pak_000_primary"}},
                "tools": [{"name": "authored_extractor", "version": "1.0.0", "sha256": "d" * 64}],
                "omissions": {"cockpit_excluded": {"reason": "Cockpit excluded in fixture.", "context": "fixture"}},
            }), encoding="utf-8")
            mw5_out = output / "donor-mw5-run-001"
            mw5_req = output / "donor-mw5-request.json"
            mw5_req.write_text(json.dumps({
                "version": 1,
                "source_kind": "mw5",
                "input": str(neutral_path),
                "output": str(mw5_out),
            }), encoding="utf-8")
            mw5_result = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "donor-import", "--request", str(mw5_req)],
                cwd=output, env=environment, capture_output=True, text=True, timeout=30)
            self.assertEqual(mw5_result.returncode, 0, mw5_result.stdout + mw5_result.stderr)
            self.assertEqual(len(mw5_result.stdout.splitlines()), 1)
            mw5_payload = json.loads(mw5_result.stdout)
            self.assertIs(mw5_payload["ok"], True)
            self.assertTrue(Path(mw5_payload["import"]).is_file())
            self.assertTrue(Path(mw5_payload["exterior"]).is_file())
            mw5_import_doc = json.loads(Path(mw5_payload["import"]).read_text(encoding="utf-8"))
            self.assertEqual(mw5_import_doc["source_kind"], "mw5")
            self.assertEqual(mw5_import_doc["identity"]["game"], "mw5")
            # Unimplemented donor operations still refuse visibly when enabled.
            unimpl_result = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "donor-fit", "--request",
                 str(output / "missing-request.json")], cwd=output, env=environment,
                capture_output=True, text=True, timeout=15)
            self.assertEqual(unimpl_result.returncode, 1, unimpl_result.stdout + unimpl_result.stderr)
            self.assertIn("missing-request.json", json.loads(unimpl_result.stdout)["message"])
            # Exercise the packaged reader handler and schema imports under -I
            # outside the checkout, without starting an executable or reading stock.
            result = subprocess.run(
                [sys.executable, "-I", "-B", str(bridge), "mw3-read-controller", "--request",
                 str(output / "missing-request.json"), "--runtime", str(output / "unused.exe"),
                 "--install", str(output / "unused-stock")], cwd=output, env=environment,
                capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
            self.assertEqual(len(result.stdout.splitlines()), 1)
            reader_error = json.loads(result.stdout)
            self.assertEqual(reader_error["context"], "mw3-read-controller")
            self.assertIn("Request", reader_error["message"])
            with self.assertRaisesRegex(ValueError, "already exist"):
                builder.build(output / "first")

    def test_installed_bundle_imports_and_builds_two_native_bases(self):
        # P11's installed check: the packaged base builder, simplifier, shared
        # reader, firepoint reader and donor_bases import under python -I -B from
        # the extracted bundle, outside the checkout, with no PYTHONPATH or cwd
        # dependency, and build both authored bases end to end.
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            archive = builder.build(output / "bundle")
            installed = output / "installed"
            with zipfile.ZipFile(archive) as package:
                package.extractall(installed)
            # Authored fit run + HD conversion assembled with the donor test helpers
            # (checkout code only builds the fixture inputs; the code under test is
            # the installed bundle's).
            helper_spec = importlib.util.spec_from_file_location(
                "test_donor_bases", ROOT / "games/mw3/mod-tools/tests/test_donor_bases.py")
            helpers = importlib.util.module_from_spec(helper_spec)
            helper_spec.loader.exec_module(helpers)
            run, conversion = helpers.make_run(output)
            request = helpers.make_request(output, run, conversion)
            request_path = output / "bases-request.json"
            request_path.write_text(json.dumps(request), encoding="utf-8")
            script = output / "smoke_bases.py"
            script.write_text("""
import json, sys
bundle, request_path, packages = sys.argv[1:4]
# The Studio brings NumPy and Pillow along; -I hides a per-user installation of them.
sys.path.append(packages)
mod_tools = bundle + "/games/mw3/mod-tools"
for extra in (mod_tools + "/muzzle-marker-studio", mod_tools, bundle + "/tools/packs"):
    if extra not in sys.path:
        sys.path.insert(0, extra)
import build_mech_base, mech_base_simplify, mech_controller_io, build_firepoint_pack
import donor_bases
with open(request_path, encoding="utf-8") as stream:
    request = json.load(stream)
print(json.dumps(donor_bases.build_native_bases(request)))
""", encoding="utf-8")
            environment = dict(os.environ)
            environment.pop("PYTHONPATH", None)
            environment.pop("CORE_CRITICAL_STUDIO_DONOR_IMPORT", None)
            result = subprocess.run(
                [sys.executable, "-I", "-B", str(script), str(installed), str(request_path),
                 str(Path(importlib.util.find_spec('numpy').origin).parents[1])],
                cwd=output, env=environment, capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            payload = json.loads(result.stdout.strip().splitlines()[-1])
            self.assertIs(payload["ok"], True, result.stdout + result.stderr)
            bases_out = Path(payload["output"])
            self.assertTrue((bases_out / "mech_authored.flt.json").is_file())
            self.assertTrue((bases_out / "mech_authored_1.flt.json").is_file())
            self.assertTrue((bases_out / "materials.json").is_file())
            report = json.loads((bases_out / "bases-report.json").read_text(encoding="utf-8"))
            for role in ("close", "distance", "materials"):
                record = report["roles"][role]
                path = bases_out / record["path"]
                self.assertEqual(
                    hashlib.sha256(path.read_bytes()).hexdigest(), record["sha256"], role)
            self.assertEqual(report["counts"]["materials_appended_by_distance"], 1)

    def test_installed_bundle_imports_and_bakes_bwnrm2(self):
        # P13's installed check: the packaged normal/cockpit chain imports under
        # python -I -B outside the checkout, and an authored BWTEX1 + OpenGL PNG recipe
        # produces a verified BWNRM2 (real output bytes, not a version string).
        from PIL import Image

        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            archive = builder.build(output / "bundle")
            installed = output / "installed"
            with zipfile.ZipFile(archive) as package:
                package.extractall(installed)
            helper_spec = importlib.util.spec_from_file_location(
                "test_donor_bases", ROOT / "games/mw3/mod-tools/tests/test_donor_bases.py")
            helpers = importlib.util.module_from_spec(helper_spec)
            helper_spec.loader.exec_module(helpers)
            _run, conversion = helpers.make_run(output)
            image = Image.new("RGB", (1, 2))
            image.putdata([(255, 128, 255), (128, 255, 255)])
            maps = output / "maps"
            maps.mkdir()
            image.save(maps / "normal.png")
            recipe_path = output / "normal-maps.json"
            recipe_path.write_text(json.dumps(
                {"material_0": {"file": "maps/normal.png", "strength": 10.2}}), encoding="utf-8")
            request = {
                "version": 1,
                "conversion": str(conversion),
                "recipe": str(recipe_path),
                "output": str(output / "surfaces-001"),
            }
            request_path = output / "surfaces-request.json"
            request_path.write_text(json.dumps(request), encoding="utf-8")
            script = output / "smoke_surfaces.py"
            script.write_text("""
import json, sys
bundle, request_path, packages = sys.argv[1:4]
# The Studio brings NumPy and Pillow along; -I hides a per-user installation of them.
sys.path.append(packages)
mod_tools = bundle + "/games/mw3/mod-tools"
for extra in (bundle + "/tools/remaster-launcher", mod_tools, bundle + "/tools/packs"):
    if extra not in sys.path:
        sys.path.insert(0, extra)
import build_mech_base, mech_controller_io, prepare_mech_normals, donor_surfaces
import donor_cockpit, convert_mech_cockpit
from mech_model_converter import cockpit, cockpit_base
with open(request_path, encoding="utf-8") as stream:
    request = json.load(stream)
print(json.dumps(donor_surfaces.prepare_surfaces(request)))
""", encoding="utf-8")
            environment = dict(os.environ)
            environment.pop("PYTHONPATH", None)
            environment.pop("CORE_CRITICAL_STUDIO_DONOR_IMPORT", None)
            result = subprocess.run(
                [sys.executable, "-I", "-B", str(script), str(installed), str(request_path),
                 str(Path(importlib.util.find_spec('numpy').origin).parents[1])],
                cwd=output, env=environment, capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            payload = json.loads(result.stdout.strip().splitlines()[-1])
            self.assertIs(payload["ok"], True, result.stdout + result.stderr)
            normals = Path(payload["normals"][0])
            data = normals.read_bytes()
            # Real BWNRM2 output: magic, one bound batch, one image, exact baked pixels.
            self.assertEqual(data[:8], b"BWNRM2\0\0")
            import struct as _struct
            batches, count = _struct.unpack_from("<II", data, 8)
            self.assertEqual((batches, count), (1, 1))
            self.assertEqual(_struct.unpack_from("<I", data, 16)[0], 0)
            self.assertEqual(data[20:52].split(b"\0")[0], b"material_0")
            # The 10.20 bake of (255,128,255)/(128,255,255), flipped: same bytes as the
            # in-checkout bake asserted by test_mech_base.py.
            self.assertEqual(data[68:], bytes([128, 254, 140, 255, 254, 128, 140, 255]))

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
            for pack_id in ("../escape", "nested/path", "x&echo", "", "a" * 65, "ÃƒÂ©"):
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
