"""Asset-free tests for the multi-wheel Mod Tools packaging helpers.

The tests build small authored wheels (ZIP files) and drive the real PowerShell
helpers from tools/mw3-remaster-launcher by dot-sourcing build_installer.ps1,
the same way the launcher's own signing checks do. The real Pillow/NumPy wheels
are never downloaded or built here; every refusal below has a case that fails
when the helper stops refusing.

Run: python -B -m unittest discover -s tests -p test_mod_tools_wheels.py -v
"""

from __future__ import annotations

import hashlib
import importlib.util
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
LAUNCHER = ROOT / "tools" / "mw3-remaster-launcher"
INSTALLER = LAUNCHER / "build_installer.ps1"
REQUIREMENTS = ROOT / "tools" / "release" / "mod-tools-requirements.txt"

# Authored pin versions for the fixture wheels; the real pins live in
# mod-tools-requirements.txt and are checked separately.
PIN_VERSION = "9.9.9"

HARNESS = r"""
param([string]$Case, [string]$ConfigPath)
$ErrorActionPreference = 'Stop'
$config = Get-Content -LiteralPath $ConfigPath -Raw | ConvertFrom-Json
. $config.Installer

function New-Staging {
    $root = Join-Path $config.Root ('staging-' + $Case + '-' + [Guid]::NewGuid().ToString('N'))
    $null = New-Item -ItemType Directory -Path $root
    $claimed = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($file in @($config.ManifestFiles)) { $null = $claimed.Add($file) }
    $peHashes = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    return [pscustomobject]@{
        ModToolsRoot = (Join-Path $root 'Tools/ModTools')
        Site = (Join-Path $root 'Tools/ModTools/site-packages')
        Claimed = $claimed
        PeHashes = $peHashes
    }
}

function Get-TestPins([string]$Requirements = $config.Requirements) {
    return Get-PinnedWheels -RequirementsPath $Requirements
}

function Invoke-Stage($staging, $wheelMap, [string]$Requirements = $config.Requirements) {
    return @(Stage-ModToolsWheels -Pins (Get-TestPins $Requirements) -SuppliedWheelPaths $wheelMap `
        -DownloadDirectory $config.Root `
        -SitePackagesRoot $staging.Site -ClaimedPaths $staging.Claimed -VerifiedPeHashes $staging.PeHashes)
}

function Assert-Refusal([string]$Label, [scriptblock]$Body, [string]$Fragment) {
    $rejected = $false
    $message = ''
    try { & $Body } catch { $rejected = $true; $message = $_.Exception.Message }
    if (-not $rejected) { throw "$Label was accepted but must be refused" }
    if ($message -notlike "*$Fragment*") { throw "$Label refused with the wrong message: $message" }
    Write-Output "PASS $Label"
}

switch ($Case) {
    'stage-ok' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        if ($staged.Count -ne 2) { throw "Expected 2 staged wheels, got $($staged.Count)" }
        $expectedFiles = 0
        $expectedPe = 0
        foreach ($w in $staged) {
            $expectedFiles += $w.Inventory.Files.Count
            $expectedPe += $w.Inventory.PeFiles.Count
        }
        $onDisk = @(Get-UnlinkedFiles -Root $staging.Site).Count
        if ($onDisk -ne $expectedFiles) { throw "site-packages holds $onDisk files, expected $expectedFiles" }
        if ($staging.PeHashes.Count -ne $expectedPe) { throw "PE pins $($staging.PeHashes.Count), expected $expectedPe" }
        foreach ($key in @($staging.PeHashes.Keys)) {
            if (-not $key.StartsWith('Tools/ModTools/site-packages/', [StringComparison]::Ordinal)) {
                throw "PE pin without the site-packages prefix: $key"
            }
        }
        Assert-WheelInventory -Root $staging.Site -Inventory @($staged | ForEach-Object { $_.Inventory })
        Write-Output "PASS stage-ok files=$onDisk pe=$expectedPe"
        break
    }
    'version-manifest' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        Write-ModToolsVersionManifest -ModToolsRoot $staging.ModToolsRoot -ToolsVersion '1.2.3' `
            -MinModStudioVersion '4.5.6' -Wheels $staged
        $manifest = Get-Content -LiteralPath (Join-Path $staging.ModToolsRoot 'tools-version.json') -Raw | ConvertFrom-Json
        if ([string]$manifest.pillow_version -cne $PIN_VERSION -or
            [string]$manifest.numpy_version -cne $PIN_VERSION) {
            throw 'tools-version.json is missing a per-wheel version field'
        }
        foreach ($field in @('pillow_wheel_sha256', 'numpy_wheel_sha256')) {
            if ([string]$manifest.$field -notmatch '^[0-9a-f]{64}$') { throw "tools-version.json field $field is not a SHA-256" }
        }
        if (-not $manifest.files -or @($manifest.files.PSObject.Properties).Count -eq 0) {
            throw 'tools-version.json is missing the installed file inventory'
        }
        Write-Output 'PASS version-manifest'
        break
    }
    'resolve-wrong-hash' {
        $pin = @(Get-TestPins | Where-Object { $_.Name -ieq 'Pillow' })[0]
        Assert-Refusal 'resolve-wrong-hash' ({ Resolve-PinnedWheel -Pin $pin -DownloadDirectory $config.Root -WheelPath $config.Bad.stray }) 'differs from its pinned SHA-256'
        break
    }
    'resolve-wrong-name' {
        $pin = @(Get-TestPins | Where-Object { $_.Name -ieq 'Pillow' })[0]
        Assert-Refusal 'resolve-wrong-name' ({ Resolve-PinnedWheel -Pin $pin -DownloadDirectory $config.Root -WheelPath $config.Bad.wrongname }) 'Expected Pillow wheel'
        break
    }
    'resolve-missing' {
        $pin = @(Get-TestPins | Where-Object { $_.Name -ieq 'Pillow' })[0]
        Assert-Refusal 'resolve-missing' ({ Resolve-PinnedWheel -Pin $pin -DownloadDirectory $config.Root -WheelPath $config.Bad.missing }) 'does not exist'
        break
    }
    'unsafe-members' {
        foreach ($entry in @($config.BadWheels)) {
            if ([string]::IsNullOrEmpty($entry.expect)) { continue }
            Assert-Refusal ('unsafe-' + $entry.name) ({ Get-WheelInventory -WheelPath $entry.path -ExpectedSha256 $entry.sha256 }) $entry.expect
        }
        Write-Output 'PASS unsafe-members'
        break
    }
    'licenses-missing' {
        $inventory = Get-WheelInventory -WheelPath $config.Bad.nolicense -ExpectedSha256 $config.Bad.nolicenseSha
        Assert-Refusal 'licenses-missing' ({ Assert-WheelLicenseFiles -Inventory $inventory -PackageName 'NumPy' -Version $PIN_VERSION }) 'ships no LICENSE file'
        break
    }
    'licenses-present' {
        $inventory = Get-WheelInventory -WheelPath $config.Wheels.numpy -ExpectedSha256 $config.NumpySha
        $licenses = Assert-WheelLicenseFiles -Inventory $inventory -PackageName 'NumPy' -Version $PIN_VERSION
        if (@($licenses).Count -lt 1) { throw 'No bundled LICENSE file reported' }
        Write-Output 'PASS licenses-present'
        break
    }
    'collide-cross-wheel' {
        $staging = New-Staging
        Assert-Refusal 'collide-cross-wheel' ({ Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Bad.crosscollide } $config.Bad.crosscollideRequirements }) 'collides'
        break
    }
    'collide-source' {
        $staging = New-Staging
        Assert-Refusal 'collide-source' ({ Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Bad.sourcecollide } $config.Bad.sourcecollideRequirements }) 'collides'
        break
    }
    'inventory-tamper' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        $victim = Join-Path $staging.Site 'PIL/__init__.py'.Replace('/', '\')
        Add-Content -LiteralPath $victim -Value 'tampered'
        Assert-Refusal 'inventory-tamper' ({ Assert-WheelInventory -Root $staging.Site -Inventory @($staged | ForEach-Object { $_.Inventory }) }) 'changed'
        break
    }
    'inventory-missing' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        Remove-Item -LiteralPath (Join-Path $staging.Site 'numpy/__init__.py'.Replace('/', '\'))
        Assert-Refusal 'inventory-missing' ({ Assert-WheelInventory -Root $staging.Site -Inventory @($staged | ForEach-Object { $_.Inventory }) }) 'count differs'
        break
    }
    'inventory-extra' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        Set-Content -LiteralPath (Join-Path $staging.Site 'extra.py') -Value 'extra'
        Assert-Refusal 'inventory-extra' ({ Assert-WheelInventory -Root $staging.Site -Inventory @($staged | ForEach-Object { $_.Inventory }) }) 'inventory count differs'
        break
    }
    'bundled-python' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        Test-BundledPythonPackages -Python $config.Python -SitePackagesRoot $staging.Site -Wheels $staged
        $empty = Join-Path $config.Root 'no packages here'
        $null = New-Item -ItemType Directory -Force -Path $empty
        Assert-Refusal 'bundled-python-missing' ({ Test-BundledPythonPackages -Python $config.Python -SitePackagesRoot $empty -Wheels $staged }) 'package check failed'
        Set-Content -LiteralPath (Join-Path $staging.Site 'numpy/__init__.py') -Value "__version__ = '1.0.0'"
        Assert-Refusal 'bundled-python-version' ({ Test-BundledPythonPackages -Python $config.Python -SitePackagesRoot $staging.Site -Wheels $staged }) 'package check failed'
        break
    }
    'inventory-renamed' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        Rename-Item -LiteralPath (Join-Path $staging.Site 'numpy\__init__.py') -NewName 'other.py'
        Assert-Refusal 'inventory-renamed' ({ Assert-WheelInventory -Root $staging.Site -Inventory @($staged | ForEach-Object { $_.Inventory }) }) 'nexpected'
        break
    }
    'single-inventory' {
        # Windows PowerShell 5.1 gives a lone object no Count, so one wheel needs its own case.
        $staging = New-Staging
        $inventory = Get-WheelInventory -WheelPath $config.Wheels.pillow -ExpectedSha256 $config.PillowSha
        Expand-WheelArchive -WheelPath $config.Wheels.pillow -Destination $staging.Site -Inventory $inventory
        Assert-WheelInventory -Root $staging.Site -Inventory $inventory
        $include = Join-Path $config.Root ('single-' + [Guid]::NewGuid().ToString('N') + '.iss')
        Write-WheelInnoInclude -PublishDirectory $staging.ModToolsRoot -Inventory $inventory -IncludePath $include
        $sources = @(Get-Content -LiteralPath $include | Where-Object { $_ -like 'Source:*' })
        if ($sources.Count -ne $inventory.Files.Count) { throw "Inno include has $($sources.Count) files" }
        Write-Output 'PASS single-inventory'
        break
    }
    'extract-existing-root' {
        $staging = New-Staging
        $null = New-Item -ItemType Directory -Path $staging.Site
        $inventory = Get-WheelInventory -WheelPath $config.Wheels.pillow -ExpectedSha256 $config.PillowSha
        Assert-Refusal 'extract-existing-root' ({ Expand-WheelArchive -WheelPath $config.Wheels.pillow -Destination $staging.Site -Inventory $inventory }) 'already exists'
        break
    }
    'inno-include' {
        $staging = New-Staging
        $staged = Invoke-Stage $staging @{ 'pillow' = $config.Wheels.pillow; 'numpy' = $config.Wheels.numpy }
        $include = Join-Path $config.Root ('include-' + [Guid]::NewGuid().ToString('N') + '.iss')
        Write-WheelInnoInclude -PublishDirectory $staging.ModToolsRoot -Inventory @($staged | ForEach-Object { $_.Inventory }) -IncludePath $include
        $lines = @(Get-Content -LiteralPath $include | Where-Object { $_ -like 'Source:*' })
        $total = 0
        foreach ($w in $staged) { $total += $w.Inventory.Files.Count }
        if ($lines.Count -ne $total) { throw "Inno include has $($lines.Count) lines, expected $total" }
        if (@($lines | Where-Object { $_ -cmatch 'sign(once|check)?' }).Count -ne 0) { throw 'Inno include carries a sign flag' }
        foreach ($w in $staged) {
            foreach ($member in @($w.Inventory.Files.Keys)) {
                $relative = 'Tools\ModTools\site-packages\' + $member.Replace('/', '\')
                $source = (Join-Path $staging.ModToolsRoot $relative).Replace('"', '""').Replace('{', '{{')
                $expected = 'Source: "' + $source + '"; DestDir: "{app}\'
                $expected += [IO.Path]::GetDirectoryName($relative) + '"; Flags: ignoreversion'
                if ($lines -cnotcontains $expected) { throw "Missing Inno member line for $member" }
            }
        }
        Write-Output "PASS inno-include lines=$total"
        break
    }
    'pins-missing-numpy' {
        Assert-Refusal 'pins-missing-numpy' ({ Get-PinnedWheels -RequirementsPath $config.RequirementsVariants.missingNumpy }) 'exactly one Pillow== and one NumPy=='
        break
    }
    'pins-duplicate-pillow' {
        Assert-Refusal 'pins-duplicate-pillow' ({ Get-PinnedWheels -RequirementsPath $config.RequirementsVariants.duplicatePillow }) 'exactly one Pillow== and one NumPy=='
        break
    }
    'pins-no-hash' {
        Assert-Refusal 'pins-no-hash' ({ Get-PinnedWheels -RequirementsPath $config.RequirementsVariants.noHash }) 'No SHA-256 hashes found'
        break
    }
    default { throw "Unknown case: $Case" }
}
"""


def make_wheel(path: Path, members: dict[str, bytes], symlinks: set[str] | None = None) -> str:
    """Write one authored wheel (a ZIP) and return its lowercase SHA-256."""
    symlinks = symlinks or set()
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for name, data in members.items():
            info = zipfile.ZipInfo(name)
            # ZipInfo turns backslashes into slashes on Windows; keep the unsafe name as written.
            info.filename = name
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o120777 if name in symlinks else 0o100644) << 16
            archive.writestr(info, data)
    return hashlib.sha256(path.read_bytes()).hexdigest()


def pillow_members(dist_info: str, with_license: bool = True) -> dict[str, bytes]:
    members = {
        "PIL/__init__.py": b"__version__ = '9.9.9'\n",
        "PIL/_imaging.pyd": b"MZ authored fixture pyd",
        "pillow.libs/helper.dll": b"MZ authored fixture bundled dll",
        f"{dist_info}/METADATA": b"Name: Pillow\nVersion: 9.9.9\n",
        f"{dist_info}/WHEEL": b"Wheel-Version: 1.0\n",
        "PIL/data/nested.txt": b"authored wheel data",
    }
    if with_license:
        members[f"{dist_info}/licenses/LICENSE"] = b"MIT-CMU authored fixture licence\n"
    return members


def numpy_members(dist_info: str, extra: dict[str, bytes] | None = None,
                  with_license: bool = True) -> dict[str, bytes]:
    members = {
        "numpy/__init__.py": b"__version__ = '9.9.9'\n",
        "numpy/_core/multiarray.pyd": b"MZ authored fixture pyd",
        "numpy/linalg/_umath_linalg.pyd": b"MZ authored fixture pyd",
        "numpy.libs/libopenblas64_p-r0.dll": b"MZ authored fixture bundled OpenBLAS dll",
        f"{dist_info}/METADATA": b"Name: numpy\nVersion: 9.9.9\n",
        f"{dist_info}/entry_points.txt": b"[console_scripts]\nf2py = numpy.f2py.f2py:main\n",
        f"{dist_info}/RECORD": b"authored record\n",
    }
    if with_license:
        # The real NumPy 2.3.5 wheel keeps one licence file directly in dist-info.
        members[f"{dist_info}/LICENSE.txt"] = b"BSD-3-Clause authored fixture licence\n"
    if extra:
        members.update(extra)
    return members


class RequirementsPinTests(unittest.TestCase):
    """The shipped requirements file pins exactly Pillow 12.3.0 and NumPy 2.3.5."""

    NUMPY_HASHES = {
        "a414504bef8945eae5f2d7cb7be2d4af77c5d1cb5e20b296c2c25b61dff2900c",
        "86945f2ee6d10cdfd67bcb4069c1662dd711f7e2a4343db5cecec06b87cf31aa",
        "00dc4e846108a382c5869e77c6ed514394bdeb3403461d25a829711041217d5b",
        "e6a0bc88393d65807d751a614207b7129a310ca4fe76a74e5c7da5fa5671417e",
        "8cba086a43d54ca804ce711b2a940b16e452807acebe7852ff327f1ecd49b0d4",
    }
    PILLOW_HASHES = {
        "8e95e1385e4998ae9694eeaa4730ba5457ff61185b3a55e2e7bea0880aef452a",
        "a2b55dd6b2a4c4b7d87ffa56bdb33fdc5fdb9a462173861a7bc097f17d91cb09",
        "1cca606cd25738df4ed873d5ad46bbdb3d83b5cbca291f6b4ff13a4df6b0bbe8",
        "962864dc93511324d51ddbb5b9f8731bf71675b93ca612a07441896f4688fb8c",
        "fdafc9cce40277e0f7a0feabce0ee50dd2fa1800f3b38015e51296b5e814048d",
        "23d27a3e0307ec2244cc51e7287b919aa68d097504ebe19df4e76a98a3eea5bd",
    }

    def test_requirements_pin_exactly_pillow_1230_and_numpy_235(self):
        text = REQUIREMENTS.read_text(encoding="utf-8")
        pins: dict[str, dict[str, set[str]]] = {}
        buffer = ""
        for raw in text.splitlines():
            stripped = raw.split("#", 1)[0].strip()
            if not stripped:
                continue
            if stripped.endswith("\\"):
                buffer += " " + stripped[:-1].strip()
                continue
            line = (buffer + " " + stripped).strip()
            buffer = ""
            if "==" in line:
                name, _, rest = line.partition("==")
                version = rest.split()[0]
                pins.setdefault(name.strip().lower(), {})[version] = set(
                    part.split("sha256:")[1]
                    for part in rest.split()
                    if part.startswith("--hash=sha256:")
                )
        self.assertEqual(set(pins), {"pillow", "numpy"})
        self.assertEqual(set(pins["pillow"]), {"12.3.0"})
        self.assertEqual(pins["pillow"]["12.3.0"], self.PILLOW_HASHES)
        self.assertEqual(set(pins["numpy"]), {"2.3.5"})
        self.assertEqual(pins["numpy"]["2.3.5"], self.NUMPY_HASHES)
        # NumPy is BSD-3-Clause and its wheel bundles OpenBLAS/LAPACK/GCC parts
        # whose licence texts ship inside the wheel's own LICENSE files.
        self.assertIn("BSD-3-Clause", text)

    def test_setup_mod_tools_reads_the_same_pins(self):
        spec = importlib.util.spec_from_file_location(
            "setup_mod_tools", ROOT / "tools/release/setup_mod_tools.py"
        )
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        self.assertEqual(
            module.pinned_versions(REQUIREMENTS), {"pillow": "12.3.0", "numpy": "2.3.5"}
        )


@unittest.skipUnless(shutil.which("pwsh") or shutil.which("powershell.exe"),
                     "PowerShell is unavailable")
class WheelHelperTests(unittest.TestCase):
    """Drive the real PowerShell wheel helpers with authored wheels."""

    @classmethod
    def setUpClass(cls):
        cls.shell = shutil.which("pwsh") or shutil.which("powershell.exe")

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        wheels = self.root / "wheels"
        wheels.mkdir()
        dist_pillow = f"pillow-{PIN_VERSION}.dist-info"
        dist_numpy = f"numpy-{PIN_VERSION}.dist-info"
        pillow_name = f"pillow-{PIN_VERSION}-cp314-cp314-win_amd64.whl"
        numpy_name = f"numpy-{PIN_VERSION}-cp314-cp314-win_amd64.whl"
        pillow_sha = make_wheel(wheels / pillow_name, pillow_members(dist_pillow))
        numpy_sha = make_wheel(wheels / numpy_name, numpy_members(dist_numpy))
        # A wheel whose bytes are fine but whose hash is not pinned.
        unpinned = wheels / "unpinned"
        unpinned.mkdir()
        make_wheel(unpinned / pillow_name, {**pillow_members(dist_pillow), "PIL/more.py": b"x"})
        # Right bytes, wrong file name.
        shutil.copyfile(wheels / pillow_name, wheels / f"other-{PIN_VERSION}-cp314-cp314-win_amd64.whl")
        bad = wheels / "bad"
        bad.mkdir()
        bad_wheels = []
        cases = [
            ("traversal", {"../escape.py": b"x"}, None, "Unsafe wheel path"),
            ("absolute", {"/escape.py": b"x"}, None, "Unsafe wheel path"),
            ("backslash", {"PIL\\evil.py": b"x"}, None, "Unsafe wheel path"),
            ("reserved", {"PIL/con.py": b"x"}, None, "Unsafe wheel path segment"),
            ("trailing-dot", {"PIL./a.py": b"x"}, None, "Unsafe wheel path segment"),
            ("symlink", {"PIL/link.py": b"x"}, {"PIL/link.py"}, "link or reparse point"),
            ("case-collision", {"PIL/a.py": b"x", "PIL/A.py": b"y"}, None, "Duplicate or case-colliding"),
            ("file-parent", {"PIL": b"x", "PIL/a.py": b"y"}, None, "Colliding wheel file/directory path"),
            ("exe-member", {"evil.exe": b"MZ x"}, None, "executable by name"),
            ("pe-at-root", {"tool.dll": b"MZ x"}, None, "Unexpected PE file location"),
            ("pe-in-dist-info", {f"{dist_numpy}/evil.dll": b"MZ x"}, None, "Unexpected PE file location"),
            ("no-license", numpy_members(dist_numpy, with_license=False), None, None),
        ]
        for name, members, symlinks, expect in cases:
            sha = make_wheel(bad / f"{name}.whl", members, symlinks)
            entry = {"name": name, "path": str(bad / f"{name}.whl"), "sha256": sha}
            if expect:
                entry["expect"] = expect
            bad_wheels.append(entry)
        # These wheels are correctly named and pinned, so only the collision can refuse them.
        collisions = {}
        for label, member in (("crosscollide", "PIL/__init__.py"),
                              ("sourcecollide", "numpy/shipped.py")):
            folder = wheels / label
            folder.mkdir()
            sha = make_wheel(folder / numpy_name, numpy_members(dist_numpy, extra={member: b"x"}))
            (folder / "requirements.txt").write_text(
                f"Pillow=={PIN_VERSION} --hash=sha256:{pillow_sha}\n"
                f"numpy=={PIN_VERSION} --hash=sha256:{sha}\n", encoding="utf-8")
            collisions[label] = str(folder / numpy_name)
            collisions[label + "Requirements"] = str(folder / "requirements.txt")
        requirements = self.root / "requirements.txt"
        requirements.write_text(
            "# Authored fixture pins.\n"
            f"Pillow=={PIN_VERSION} \\\n"
            f"    --hash=sha256:{pillow_sha}\n"
            f"numpy=={PIN_VERSION} \\\n"
            f"    --hash=sha256:{numpy_sha}\n",
            encoding="utf-8",
        )
        variants = self.root / "variants"
        variants.mkdir()
        (variants / "missing-numpy.txt").write_text(
            f"Pillow=={PIN_VERSION} --hash=sha256:{pillow_sha}\n", encoding="utf-8")
        (variants / "duplicate-pillow.txt").write_text(
            f"Pillow=={PIN_VERSION} --hash=sha256:{pillow_sha}\n"
            f"Pillow=={PIN_VERSION} --hash=sha256:{pillow_sha}\n"
            f"numpy=={PIN_VERSION} --hash=sha256:{numpy_sha}\n",
            encoding="utf-8")
        (variants / "no-hash.txt").write_text(
            f"Pillow=={PIN_VERSION}\nnumpy=={PIN_VERSION} --hash=sha256:{numpy_sha}\n",
            encoding="utf-8")
        config = {
            "installer": str(INSTALLER),
            "root": str(self.root),
            "requirements": str(requirements),
            "wheels": {
                "pillow": str(wheels / pillow_name),
                "numpy": str(wheels / numpy_name),
            },
            "PillowSha": pillow_sha,
            "NumpySha": numpy_sha,
            "Bad": {
                "stray": str(unpinned / pillow_name),
                "wrongname": str(wheels / f"other-{PIN_VERSION}-cp314-cp314-win_amd64.whl"),
                "missing": str(wheels / "missing.whl"),
                "nolicense": str(bad / "no-license.whl"),
                "nolicenseSha": next(e["sha256"] for e in bad_wheels if e["name"] == "no-license"),
                **collisions,
            },
            "BadWheels": bad_wheels,
            "RequirementsVariants": {
                "missingNumpy": str(variants / "missing-numpy.txt"),
                "duplicatePillow": str(variants / "duplicate-pillow.txt"),
                "noHash": str(variants / "no-hash.txt"),
            },
            "ManifestFiles": [
                "games/mw3/mod-tools/studio_bridge.py",
                "tools/release/mod-tools-requirements.txt",
                "LICENSE",
                "site-packages/numpy/shipped.py",
            ],
            "PinVersion": PIN_VERSION,
            "Python": sys.executable,
        }
        config_path = self.root / "config.json"
        config_path.write_text(json.dumps(config), encoding="utf-8")
        self.config_path = config_path
        harness = self.root / "harness.ps1"
        harness.write_text(
            HARNESS.replace("$PIN_VERSION", f"'{PIN_VERSION}'"), encoding="utf-8"
        )
        self.harness = harness

    def run_case(self, case: str) -> subprocess.CompletedProcess:
        return subprocess.run(
            [self.shell, "-NoProfile", "-NonInteractive", "-File", str(self.harness),
             "-Case", case, "-ConfigPath", str(self.config_path)],
            capture_output=True, text=True, timeout=120, check=False,
        )

    def assert_case_passes(self, case: str, fragment: str = "PASS") -> None:
        result = self.run_case(case)
        self.assertEqual(
            result.returncode, 0,
            f"case {case} failed:\nstdout={result.stdout}\nstderr={result.stderr}",
        )
        self.assertIn(fragment, result.stdout, f"case {case} stdout: {result.stdout}")

    def test_stage_two_wheels_into_one_site_packages(self):
        self.assert_case_passes("stage-ok", "PASS stage-ok")

    def test_tools_version_manifest_records_every_wheel(self):
        self.assert_case_passes("version-manifest")

    def test_resolve_refuses_wrong_hash_wrong_name_and_missing_file(self):
        self.assert_case_passes("resolve-wrong-hash", "PASS resolve-wrong-hash")
        self.assert_case_passes("resolve-wrong-name", "PASS resolve-wrong-name")
        self.assert_case_passes("resolve-missing", "PASS resolve-missing")

    def test_inventory_refuses_unsafe_names_links_and_collisions(self):
        self.assert_case_passes("unsafe-members")

    def test_inventory_refuses_unexpected_pe_files_by_name(self):
        for case in ("exe-member", "pe-at-root", "pe-in-dist-info"):
            with self.subTest(pe=case):
                result = self.run_case("unsafe-members")
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn(f"PASS unsafe-{case}", result.stdout)

    def test_license_files_are_required_inside_the_wheel(self):
        self.assert_case_passes("licenses-missing", "PASS licenses-missing")
        self.assert_case_passes("licenses-present")

    def test_staging_refuses_cross_wheel_and_source_collisions(self):
        self.assert_case_passes("collide-cross-wheel", "PASS collide-cross-wheel")
        self.assert_case_passes("collide-source", "PASS collide-source")

    def test_final_inventory_catches_tamper_missing_and_extra_files(self):
        self.assert_case_passes("inventory-tamper", "PASS inventory-tamper")
        self.assert_case_passes("inventory-missing", "PASS inventory-missing")
        self.assert_case_passes("inventory-extra", "PASS inventory-extra")
        self.assert_case_passes("inventory-renamed", "PASS inventory-renamed")

    def test_extraction_refuses_an_existing_root_without_the_shared_flag(self):
        self.assert_case_passes("extract-existing-root", "PASS extract-existing-root")

    def test_bundled_python_finds_only_the_staged_packages(self):
        self.assert_case_passes("bundled-python", "PASS bundled-python-version")
        self.assert_case_passes("bundled-python", "PASS bundled-python-missing")

    def test_one_wheel_inventory_is_checked_and_listed(self):
        self.assert_case_passes("single-inventory", "PASS single-inventory")

    def test_inno_include_lists_every_member_of_every_wheel(self):
        self.assert_case_passes("inno-include", "PASS inno-include")

    def test_pin_parsing_refuses_incomplete_requirements(self):
        self.assert_case_passes("pins-missing-numpy", "PASS pins-missing-numpy")
        self.assert_case_passes("pins-duplicate-pillow", "PASS pins-duplicate-pillow")
        self.assert_case_passes("pins-no-hash", "PASS pins-no-hash")


if __name__ == "__main__":
    unittest.main()
