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
mech3ax = load_release_module("mech3ax_package")


def mech3ax_fixture(root: Path):
    """Build a small authored Mech3AX archive, pins and side files; never the real one."""
    folder = "mech3ax-fixture-v1"
    contents = {
        "unzbd.exe": b"fixture unzbd program",
        "rezbd.exe": b"fixture rezbd program",
        "LICENSE": b"fixture EUPL licence text",
        "README.md": b"fixture readme",
        "mech3ax-fixture.dll": b"runtime library, never shipped",
    }
    archive = root / "mech3ax-fixture.zip"
    with zipfile.ZipFile(archive, "w") as package:
        for name, data in contents.items():
            package.writestr(f"{folder}/{name}", data)
    source_zip = root / "source.zip"
    source_zip.write_bytes(b"fixture source zip")
    notices = root / "notices.txt"
    notices.write_bytes(b"fixture library notices")
    pins = {
        "schema_version": 1,
        "package": "Mech3AX",
        "version": "v0.7.0-rc3",
        "platform": "x86_64-pc-windows-msvc",
        "licence": "EUPL-1.2",
        "source_commit": "cbb838fd8b628417abe61dee6132c350a2375f33",
        "archive_folder": folder,
        "notice_sha256": hashlib.sha256(mech3ax.NOTICE.read_bytes()).hexdigest(),
        "source_zip": {
            "name": "source.zip",
            "sha256": hashlib.sha256(b"fixture source zip").hexdigest(),
        },
        "library_notices": {
            "name": "LIBRARY-NOTICES.txt",
            "sha256": hashlib.sha256(b"fixture library notices").hexdigest(),
        },
        "files": [
            {
                "archive_name": name,
                "name": name,
                "sha256": hashlib.sha256(data).hexdigest(),
            }
            for name, data in contents.items()
            if name != "mech3ax-fixture.dll"
        ],
    }
    pins_path = root / "mech3ax.json"
    pins_path.write_text(json.dumps(pins, indent=2), encoding="utf-8")
    return archive, source_zip, notices, pins_path, contents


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
                        WindowsSigning=True, ModToolsWheelInclude=True,
                        ModToolsMech3axInclude=True)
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
                                        r"Tools\ModTools\site-packages\*",
                                        r"Tools\ModTools\third-party\mech3ax\*"):
                            self.assertIn("," + payload, exclusions)
                        self.assertIn("#include ModToolsWheelInclude", files)
                        self.assertIn("#include ModToolsMech3axInclude", files)
                    else:
                        self.assertEqual(exclusions, r",ModStudio\*,Tools\ModTools\*")
                        self.assertNotIn('Source: "{#PublishDirectory}\\ModStudio\\', files)
                        self.assertNotIn('Source: "{#PublishDirectory}\\Tools\\ModTools\\', files)
                    self.assertNotRegex(wildcard, r"(?i)Flags:[^\n]*\bsign(once|check)?\b")
                    self.assertIn("SignedUninstaller=yes", sections["[Setup]"])
        self.assertRegex(self.read("installer.iss"),
                         r"(?s)#ifndef ModToolsWheelInclude\s+#error")
        self.assertRegex(self.read("installer.iss"),
                         r"(?s)#ifndef ModToolsMech3axInclude\s+#error")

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
        for option in ("IncludeModStudio", "PlannerPythonArchive", "PillowWheel",
                       "Mech3AxArchive", "Mech3AxSource", "Mech3AxNotices"):
            self.assertRegex(wrapper, rf"{option}\s*=\s*\${option}")
        self.assertNotIn("-Encoding utf8NoBOM", wrapper)
        self.assertIn("[Text.UTF8Encoding]::new($false)", wrapper)
        self.assertLess(wrapper.index("Assert-InstallerStudioReceipt"),
                        wrapper.index("'build_ccupdate.ps1'"))
        self.assertGreaterEqual(wrapper.count("Assert-InstallerStudioReceipt"), 2)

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
            ("ordinary", "", "Select an installed Inno Setup", None),
            ("omitted", "IncludeModStudio=$false;", "Select an installed Inno Setup", None),
            ("runtime-default", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;",
             "Select an installed Inno Setup", None),
            ("runtime-omitted", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;IncludeModStudio=$false;",
             "Select an installed Inno Setup", None),
            ("runtime-explicit", "NativePreviewDirectory='unused';NativePreviewUpgradeOnly=$true;IncludeModStudio=$true;",
             "Cannot combine", None),
            ("wheel-without-studio", "IncludeModStudio=$false;PillowWheel='unused';",
             "Supply -IncludeModStudio", None),
            ("mech3ax-without-studio", "IncludeModStudio=$false;Mech3AxArchive='unused';",
             "Supply -IncludeModStudio", None),
            ("studio-without-mech3ax", "",
             "IncludeModStudio requires -Mech3AxArchive", "existing"),
        ]
        with tempfile.TemporaryDirectory() as temporary:
            for name, options, expected, compiler in cases:
                with self.subTest(name=name):
                    output = Path(temporary) / name
                    script = Path(temporary) / "options.ps1"
                    escaped_output = str(output).replace("'", "''")
                    # An existing file stands in for the compiler so the Mech3AX check is reached.
                    if compiler == "existing":
                        compiler_value = f"'{installer}'"
                    else:
                        compiler_value = "'missing-compiler.exe'"
                    script.write_text(f"""
$ErrorActionPreference = 'Stop'
$arguments = @{{Compiler={compiler_value};OutputDirectory='{escaped_output}';{options}}}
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


class Mech3AxPackageTests(unittest.TestCase):
    """The pinned Mech3AX programs, collected from small authored fixture archives."""

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.root = Path(self.temporary.name)
        (self.archive, self.source_zip, self.notices,
         self.pins, self.contents) = mech3ax_fixture(self.root)

    def tearDown(self):
        self.temporary.cleanup()

    def collect(self, archive=None, source_zip="keep", notices="keep"):
        return mech3ax.collect(
            archive or self.archive,
            self.source_zip if source_zip == "keep" else source_zip,
            self.notices if notices == "keep" else notices,
            pins_path=self.pins,
        )

    def rewrite_archive(self, changes=None, drop=()):
        changed = self.root / "changed.zip"
        with zipfile.ZipFile(self.archive) as source, zipfile.ZipFile(changed, "w") as out:
            for name in source.namelist():
                leaf = name.split("/", 1)[1]
                if leaf in drop:
                    continue
                out.writestr(name, (changes or {}).get(leaf, source.read(name)))
        return changed

    def rewrite_pins(self, edit):
        document = json.loads(self.pins.read_text(encoding="utf-8"))
        edit(document)
        self.pins.write_text(json.dumps(document, indent=2), encoding="utf-8")

    def test_collect_returns_exactly_the_pinned_files(self):
        staged = self.collect()
        self.assertEqual(set(staged), {
            "third-party/mech3ax/unzbd.exe",
            "third-party/mech3ax/rezbd.exe",
            "third-party/mech3ax/LICENSE",
            "third-party/mech3ax/README.md",
            "third-party/mech3ax/source.zip",
            "third-party/mech3ax/LIBRARY-NOTICES.txt",
            "third-party/mech3ax/NOTICE.txt",
        })
        self.assertEqual(staged["third-party/mech3ax/unzbd.exe"], self.contents["unzbd.exe"])
        self.assertEqual(staged["third-party/mech3ax/rezbd.exe"], self.contents["rezbd.exe"])
        self.assertNotIn(b"never shipped", b"".join(staged.values()))

    def test_changed_program_is_refused(self):
        archive = self.rewrite_archive({"unzbd.exe": b"changed program"})
        with self.assertRaisesRegex(ValueError, "unzbd.exe"):
            self.collect(archive=archive)

    def test_missing_licence_is_refused(self):
        archive = self.rewrite_archive(drop=("LICENSE",))
        with self.assertRaisesRegex(ValueError, "LICENSE"):
            self.collect(archive=archive)

    def test_missing_source_zip_stops_the_build(self):
        with self.assertRaisesRegex(ValueError, "source ZIP"):
            self.collect(source_zip=None)

    def test_missing_library_notices_stops_the_build(self):
        with self.assertRaisesRegex(ValueError, "library notices"):
            self.collect(notices=None)

    def test_null_pin_is_refused_and_names_the_missing_part(self):
        self.rewrite_pins(lambda document: document["files"][2].update({"sha256": None}))
        with self.assertRaisesRegex(ValueError, "LICENSE.*still missing"):
            self.collect()
        self.rewrite_pins(lambda document: (
            document["files"][2].update(
                {"sha256": hashlib.sha256(self.contents["LICENSE"]).hexdigest()}),
            document["source_zip"].update({"sha256": None})))
        with self.assertRaisesRegex(ValueError, "source_zip.*still missing"):
            self.collect()

    def test_dll_is_never_packed(self):
        self.rewrite_pins(lambda document: document["files"].append({
            "archive_name": "mech3ax-fixture.dll",
            "name": "mech3ax-fixture.dll",
            "sha256": hashlib.sha256(self.contents["mech3ax-fixture.dll"]).hexdigest(),
        }))
        with self.assertRaisesRegex(ValueError, "never packaged"):
            mech3ax.read_pins(self.pins)

    def test_duplicate_shipped_names_are_refused(self):
        self.rewrite_pins(lambda document: document["files"].append(
            dict(document["files"][0])))
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            self.collect()

    def test_unknown_and_missing_pin_keys_are_errors(self):
        self.rewrite_pins(lambda document: document.update({"extra": 1}))
        with self.assertRaisesRegex(ValueError, "Unknown key"):
            mech3ax.read_pins(self.pins)
        self.rewrite_pins(lambda document: (document.pop("extra"), document.pop("licence")))
        with self.assertRaisesRegex(ValueError, "Missing key"):
            mech3ax.read_pins(self.pins)

    def test_pins_without_the_licence_or_readme_are_refused(self):
        for name in ("unzbd.exe", "rezbd.exe", "LICENSE", "README.md"):
            with self.subTest(name=name):
                original = self.pins.read_bytes()
                self.rewrite_pins(lambda document: document.update(files=[
                    entry for entry in document["files"] if entry["name"] != name]))
                with self.assertRaisesRegex(ValueError, "must be exactly"):
                    self.collect()
                self.pins.write_bytes(original)

    def test_release_commands_cannot_choose_other_pins(self):
        for module in (builder, mech3ax):
            self.assertNotRegex(Path(module.__file__).read_text(encoding="utf-8"),
                                r'"--(mech3ax-)?pins"')

    def test_changed_notice_is_refused(self):
        changed = self.root / "changed-notice.txt"
        changed.write_bytes(mech3ax.NOTICE.read_bytes() + b"changed")
        with patch.object(mech3ax, "NOTICE", changed):
            with self.assertRaisesRegex(ValueError, "NOTICE.txt does not match"):
                self.collect()

    def test_committed_pins_match_the_committed_notice(self):
        pins = mech3ax.read_pins()
        self.assertEqual(pins["notice_sha256"],
                         hashlib.sha256(mech3ax.NOTICE.read_bytes()).hexdigest())
        self.assertTrue(all(entry["sha256"] for entry in pins["files"]))
        library_notices = mech3ax.PINS.with_name("mech3ax-library-notices.html")
        self.assertEqual(pins["library_notices"]["sha256"],
                         hashlib.sha256(library_notices.read_bytes()).hexdigest())

    def test_release_inputs_are_checked_before_anything_is_signed(self):
        shell = shutil.which("pwsh") or shutil.which("powershell.exe")
        if not shell:
            self.skipTest("PowerShell is unavailable")
        helpers = ROOT / "tools/mw3-remaster-launcher/native_preview_helpers.ps1"
        script = self.root / "inputs.ps1"
        script.write_text("""param($Helpers, $Pins, $Archive, $Source, $Notices)
$ErrorActionPreference = 'Stop'
. $Helpers
try {
    Assert-Mech3AxReleaseInputs -PinsPath $Pins -Archive $Archive -SourceZip $Source `
        -LibraryNotices $Notices
    Write-Output 'ACCEPTED'
} catch { Write-Output $_.Exception.Message }
""", encoding="utf-8")

        def check(source=self.source_zip):
            result = subprocess.run(
                [shell, "-NoProfile", "-NonInteractive", "-File", str(script), str(helpers),
                 str(self.pins), str(self.archive), str(source), str(self.notices)],
                capture_output=True, text=True, timeout=60, check=False)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            return result.stdout

        self.assertIn("ACCEPTED", check())
        self.assertIn("requires -Mech3AxArchive", check(source=""))
        self.assertIn("Missing Mech3AX input file", check(source=self.root / "gone.zip"))
        self.assertIn("does not match the source_zip", check(source=self.notices))
        self.rewrite_pins(lambda document: document["source_zip"].update({"sha256": None}))
        self.assertIn("no sha256 for source_zip", check())
        release = (helpers.parent / "build_launcher_release.ps1").read_text(encoding="utf-8")
        self.assertLess(release.index("Assert-Mech3AxReleaseInputs"),
                        release.index("'sign_native_preview.ps1'"))

    def test_verify_accepts_a_staged_folder_and_refuses_extra_or_changed_files(self):
        staged = self.root / "staged"
        for relative, data in self.collect().items():
            destination = staged / relative.removeprefix("third-party/mech3ax/")
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(data)
        mech3ax.verify(staged, pins_path=self.pins)
        (staged / "extra.txt").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "Unexpected file"):
            mech3ax.verify(staged, pins_path=self.pins)
        (staged / "extra.txt").unlink()
        (staged / "empty").mkdir()
        with self.assertRaisesRegex(ValueError, "Unexpected folder"):
            mech3ax.verify(staged, pins_path=self.pins)
        (staged / "empty").rmdir()
        (staged / "unzbd.exe").write_bytes(b"changed program")
        with self.assertRaisesRegex(ValueError, "changed"):
            mech3ax.verify(staged, pins_path=self.pins)

    def test_command_line_stage_and_verify(self):
        staged = self.root / "cli-staged"
        # The command line has no option for other pins, so a copy beside the fixture pins is run.
        script = self.root / "mech3ax_package.py"
        shutil.copy2(mech3ax.__file__, script)
        shutil.copy2(mech3ax.NOTICE, self.root / mech3ax.NOTICE.name)
        stage = subprocess.run(
            [sys.executable, "-I", "-B", str(script), "stage",
             "--archive", str(self.archive), "--source-zip", str(self.source_zip),
             "--library-notices", str(self.notices),
             "--output", str(staged)],
            capture_output=True, text=True, timeout=60, check=False,
        )
        self.assertEqual(stage.returncode, 0, stage.stdout + stage.stderr)
        verify = subprocess.run(
            [sys.executable, "-I", "-B", str(script), "verify",
             "--folder", str(staged)],
            capture_output=True, text=True, timeout=60, check=False,
        )
        self.assertEqual(verify.returncode, 0, verify.stdout + verify.stderr)
        (staged / "extra.txt").write_bytes(b"extra")
        broken = subprocess.run(
            [sys.executable, "-I", "-B", str(script), "verify",
             "--folder", str(staged)],
            capture_output=True, text=True, timeout=60, check=False,
        )
        self.assertEqual(broken.returncode, 1)
        # build_installer.ps1 can only repeat what is on standard output.
        self.assertIn("Unexpected file", broken.stdout)


class ReleaseToolsTests(unittest.TestCase):
    def test_package_exact_inventory_and_reproducibility(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary)
            archive, source_zip, notices, pins, _ = mech3ax_fixture(output)
            inputs = dict(mech3ax_archive=archive, mech3ax_source=source_zip,
                          mech3ax_notices=notices, mech3ax_pins=pins)
            first = builder.build(output / "first", **inputs)
            second = builder.build(output / "second", **inputs)
            self.assertEqual(first.read_bytes(), second.read_bytes())
            with zipfile.ZipFile(first) as package:
                names = set(package.namelist())
                manifest = json.loads(builder.MANIFEST.read_text())
                shipped = {f"third-party/mech3ax/{name}" for name in (
                    "unzbd.exe", "rezbd.exe", "LICENSE", "README.md",
                    "source.zip", "LIBRARY-NOTICES.txt", "NOTICE.txt")}
                expected_names = set(manifest["files"]) | {"PACKAGE-CONTENTS.json"} | shipped
                self.assertEqual(names, expected_names)
                self.assertIn("games/mw3/mod-tools/studio_bridge.py", names)
                self.assertIn("games/mw3/mod-tools/studio_bridge_map.py", names)
                self.assertIn("games/mw3/mod-tools/studio_bridge_mech.py", names)
                for expected in (
                    "games/mw3/mod-tools/editor/core/environment.py",
                    "games/mw3/mod-tools/editor/core/map_assets.py",
                    "games/mw3/mod-tools/editor/core/map_cache.py",
                    "games/mw3/mod-tools/editor/core/map_catalog.py",
                    "games/mw3/mod-tools/editor/core/map_scenery.py",
                    "games/mw3/mod-tools/editor/core/map_world.py",
                ):
                    self.assertIn(expected, names)
                # Exactly the two Mech3AX programs may be executables in the package.
                programs = sorted(name for name in names if name.endswith((".exe", ".dll")))
                self.assertEqual(programs, ["third-party/mech3ax/rezbd.exe",
                                            "third-party/mech3ax/unzbd.exe"])
                self.assertFalse(any(name.startswith(("local/", "MW3/", "reports/", "mods/"))
                                     or name.endswith((".zbd", "game_assets_3d.json"))
                                     for name in names))
                for entry in json.loads(package.read("PACKAGE-CONTENTS.json"))["files"]:
                    self.assertEqual(hashlib.sha256(package.read(entry["path"])).hexdigest(), entry["sha256"])
            with self.assertRaisesRegex(ValueError, "already exist"):
                builder.build(output / "first", **inputs)

    def test_package_requires_the_mech3ax_inputs(self):
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaisesRegex(ValueError, "--mech3ax-archive"):
                builder.build(Path(temporary) / "out")

    def test_bundled_pack_checker_has_every_schema_it_reads(self):
        # check_pack.py ships in the bundle and reads these schemas at check time; a missing
        # one would make the bundled checker refuse valid packs.
        root = Path(__file__).resolve().parents[1]
        source = (root / "tools/packs/check_pack.py").read_text(encoding="utf-8")
        schemas = set(re.findall(r'"(docs/packs/schemas/[a-z0-9-]+\.schema\.json)"', source))
        self.assertTrue(schemas)
        bundled = set(json.loads(builder.MANIFEST.read_text())["files"])
        self.assertEqual(schemas - bundled, set())

    def test_packaged_files_run_map_bridge_and_import_export_entry_alone(self):
        # Copy only the files listed in mod-tools-files.json into an isolated folder so a
        # missing runtime dependency fails here instead of shipping in an installer.
        entries = builder.package_entries(ROOT)
        with tempfile.TemporaryDirectory() as temporary:
            staged = Path(temporary) / "staged"
            for relative, content in entries.items():
                destination = staged / relative
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(content)

            tools_dir = Path(temporary) / "mech3ax"
            tools_dir.mkdir()
            (tools_dir / "unzbd.exe").write_bytes(b"authored converter placeholder")
            missing_install = Path(temporary) / "missing-install"
            cache_dir = Path(temporary) / "cache"
            bridge = staged / "games/mw3/mod-tools/studio_bridge.py"

            result = subprocess.run(
                [
                    sys.executable,
                    "-I",
                    "-B",
                    str(bridge),
                    "map-prepare",
                    "--base",
                    "c1",
                    "--game-root",
                    str(missing_install),
                    "--mech3ax-dir",
                    str(tools_dir),
                    "--cache-dir",
                    str(cache_dir),
                ],
                capture_output=True,
                text=True,
                encoding="utf-8",
                timeout=60,
                check=False,
            )
            self.assertEqual(result.returncode, 1)
            self.assertNotIn("Traceback", result.stderr)
            lines = [line for line in result.stdout.splitlines() if line.strip()]
            self.assertEqual(len(lines), 1, result.stdout + result.stderr)
            payload = json.loads(lines[0])
            self.assertEqual(set(payload), {"ok", "context", "message"})
            self.assertFalse(payload["ok"])
            self.assertEqual(payload["context"], "install")

            import_check = subprocess.run(
                [
                    sys.executable,
                    "-I",
                    "-B",
                    "-c",
                    (
                        "import sys; sys.path.insert(0, sys.argv[1]); "
                        "from editor.core.map_pack import build_mw3pack; "
                        "from editor.core import map_world; "
                        "assert callable(build_mw3pack)"
                    ),
                    str(staged / "games/mw3/mod-tools"),
                ],
                capture_output=True,
                text=True,
                encoding="utf-8",
                timeout=60,
                check=False,
            )
            self.assertEqual(import_check.returncode, 0, import_check.stdout + import_check.stderr)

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

    def test_shipped_converters_are_the_default_until_a_folder_is_saved(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            shipped = root / "third-party" / "mech3ax"
            shipped.mkdir(parents=True)
            (shipped / "unzbd.exe").write_bytes(b"authored fixture only")
            settings = root / "settings.json"
            with patch.dict(os.environ, {"MW34_MOD_TOOLS_CONFIG": str(settings)}), \
                    patch.object(config, "SHIPPED_TOOL_DIR", shipped):
                self.assertEqual(config.tool_directory(), shipped)
                setup.write_settings(settings, {
                    "schema_version": 1, "mech3ax_dir": str(root / "own tools")})
                self.assertEqual(config.tool_directory(), root / "own tools")

    @unittest.skipUnless(sys.platform == "win32", "Setup needs Windows")
    def test_setup_needs_only_the_game_folder_with_the_shipped_converters(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary).resolve()
            shipped = root / "tools" / "third-party" / "mech3ax"
            shipped.mkdir(parents=True)
            python = root / "tools" / ".venv-mod-tools" / "Scripts" / "python.exe"
            python.parent.mkdir(parents=True)
            python.write_bytes(b"authored fixture only")
            settings = root / "settings.json"
            with patch.dict(os.environ, {"MW34_MOD_TOOLS_CONFIG": str(settings)}), \
                    patch.object(setup, "SHIPPED_TOOL_DIR", shipped), \
                    patch.object(setup, "ROOT", root / "tools"), \
                    patch.object(setup, "validate_inputs") as validate, \
                    patch.object(setup.venv, "EnvBuilder"), \
                    patch.object(setup.subprocess, "run"):
                self.assertEqual(setup.main(["--game-root", str(root / "game")]), 0)
            validate.assert_called_once_with(root / "game", shipped)
            # A saved path to the shipped copy would be wrong after the tools are moved.
            self.assertNotIn("mech3ax_dir", json.loads(settings.read_text(encoding="utf-8")))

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
