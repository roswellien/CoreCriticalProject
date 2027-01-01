# Shared helpers for signing and verifying staged MW3-RE native preview directories.
# Kept parameterless so callers can dot-source them without overwriting their own param() bindings.

function Assert-UnlinkedPath {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [switch]$IncludeParents
    )

    $current = [IO.Path]::GetFullPath($Path)
    while ($current) {
        if ([IO.File]::Exists($current) -or [IO.Directory]::Exists($current)) {
            $item = Get-Item -LiteralPath $current -Force
            if ($item.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
                throw "Path contains a link or reparse point: $current"
            }
        }
        if (-not $IncludeParents) {
            break
        }
        $parent = [IO.Path]::GetDirectoryName($current)
        if (-not $parent -or $parent -eq $current) {
            break
        }
        $current = $parent
    }
}

function Get-UnlinkedFiles {
    param(
        [Parameter(Mandatory = $true)][string]$Root
    )

    $fullRoot = [IO.Path]::GetFullPath($Root)
    if (-not (Test-Path -LiteralPath $fullRoot -PathType Container)) {
        throw "Directory does not exist: $fullRoot"
    }
    Assert-UnlinkedPath -Path $fullRoot -IncludeParents
    $prefix = $fullRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar

    $byRelative = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    $pending = New-Object 'System.Collections.Generic.Stack[string]'
    $pending.Push($fullRoot)

    while ($pending.Count -gt 0) {
        $dir = $pending.Pop()
        Assert-UnlinkedPath -Path $dir

        foreach ($childDir in [IO.Directory]::GetDirectories($dir)) {
            $attrs = [IO.File]::GetAttributes($childDir)
            if (($attrs -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
                throw "Directory contains a link or reparse point: $childDir"
            }
            $pending.Push($childDir)
        }

        foreach ($childFile in [IO.Directory]::GetFiles($dir)) {
            $attrs = [IO.File]::GetAttributes($childFile)
            if (($attrs -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
                throw "File is a link or reparse point: $childFile"
            }
            $relative = $childFile.Substring($prefix.Length).Replace('\', '/')
            $byRelative[$relative] = $childFile
        }
    }

    $sortedKeys = [string[]]$byRelative.Keys
    [System.Array]::Sort($sortedKeys, [System.StringComparer]::Ordinal)

    $results = New-Object 'System.Collections.Generic.List[object]'
    foreach ($key in $sortedKeys) {
        $results.Add([pscustomobject]@{
                RelativePath = $key
                FullName     = $byRelative[$key]
            })
    }
    return $results.ToArray()
}

function Copy-UnlinkedDirectory {
    param(
        [Parameter(Mandatory = $true)][string]$Source,
        [Parameter(Mandatory = $true)][string]$Destination
    )

    $destFull = [IO.Path]::GetFullPath($Destination)
    Assert-UnlinkedPath -Path $destFull -IncludeParents
    if (-not (Test-Path -LiteralPath $destFull -PathType Container)) {
        New-Item -ItemType Directory -Path $destFull | Out-Null
    }

    foreach ($entry in @(Get-UnlinkedFiles -Root $Source)) {
        $targetPath = [IO.Path]::GetFullPath((Join-Path $destFull ($entry.RelativePath.Replace('/', '\'))))
        $targetDir = [IO.Path]::GetDirectoryName($targetPath)
        if (-not (Test-Path -LiteralPath $targetDir -PathType Container)) {
            [IO.Directory]::CreateDirectory($targetDir) | Out-Null
        }
        [IO.File]::Copy($entry.FullName, $targetPath, $false)
        $destAttrs = [IO.File]::GetAttributes($targetPath)
        if (($destAttrs -band [IO.FileAttributes]::ReadOnly) -ne 0) {
            [IO.File]::SetAttributes($targetPath, $destAttrs -band (-bnot [IO.FileAttributes]::ReadOnly))
        }
    }
}

function Get-PeFiles {
    param(
        [Parameter(Mandatory = $true)][string]$Root
    )

    $peExtensions = @('.exe', '.dll', '.pyd')
    $pePaths = New-Object 'System.Collections.Generic.List[string]'
    foreach ($entry in @(Get-UnlinkedFiles -Root $Root)) {
        $ext = [IO.Path]::GetExtension($entry.FullName).ToLowerInvariant()
        if ($peExtensions -contains $ext) {
            $pePaths.Add($entry.FullName)
        }
    }
    return $pePaths.ToArray()
}

function Test-ValidTimestampedSignature {
    param(
        [Parameter(Mandatory = $true)][string]$Path
    )

    $sig = Get-AuthenticodeSignature -LiteralPath $Path
    return ($sig.Status -eq 'Valid' -and [bool]$sig.TimeStamperCertificate)
}

function Assert-AllBinariesSigned {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [System.Collections.Generic.Dictionary[string,string]]$VerifiedPeHashes
    )

    $fullRoot = [IO.Path]::GetFullPath($Root)
    $prefix = $fullRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    foreach ($pePath in @(Get-PeFiles -Root $fullRoot)) {
        $relative = $pePath.Substring($prefix.Length).Replace('\', '/')
        if ($null -ne $VerifiedPeHashes -and $VerifiedPeHashes.ContainsKey($relative)) {
            $actualHash = (Get-FileHash -LiteralPath $pePath -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($actualHash -cne $VerifiedPeHashes[$relative]) {
                throw "Verified wheel PE changed: $relative"
            }
            continue
        }
        if (-not (Test-ValidTimestampedSignature -Path $pePath)) {
            throw "Publish directory contains unsigned or untimestamped PE binaries: $relative"
        }
    }
}

function Get-WheelInventory {
    param(
        [Parameter(Mandatory = $true)][string]$WheelPath,
        [Parameter(Mandatory = $true)][string]$ExpectedSha256
    )

    Assert-UnlinkedPath -Path $WheelPath -IncludeParents
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    # Inspect and later extract this same verified byte snapshot, not a reopened path.
    $archiveBytes = [IO.File]::ReadAllBytes($WheelPath)
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $actualHash = [BitConverter]::ToString($sha.ComputeHash($archiveBytes)).Replace('-', '').ToLowerInvariant()
        if ($ExpectedSha256 -notmatch '^[0-9a-fA-F]{64}$' -or $actualHash -cne $ExpectedSha256.ToLowerInvariant()) {
            throw 'Wheel archive differs from its verified SHA-256'
        }
        $files = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
        $peFiles = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
        $paths = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::OrdinalIgnoreCase)
        $explicitEntries = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $memory = [IO.MemoryStream]::new($archiveBytes, $false)
        $archive = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Read)
        try {
            foreach ($entry in $archive.Entries) {
                $name = $entry.FullName
                $isDirectory = $name.EndsWith('/')
                $relative = $(if ($isDirectory) { $name.Substring(0, $name.Length - 1) } else { $name })
                if (-not $relative -or $relative.Contains('\') -or $relative.StartsWith('/')) {
                    throw "Unsafe wheel path: $name"
                }
                $segments = $relative.Split('/')
                foreach ($segment in $segments) {
                    if (-not $segment -or $segment -eq '.' -or $segment -eq '..' -or
                        $segment -match '[<>:"|?*\x00-\x1f{}]' -or $segment -match '[. ]$' -or
                        $segment -match '^(?i:CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(?:\.|$)') {
                        throw "Unsafe wheel path segment: $name"
                    }
                }
                $unixMode = ($entry.ExternalAttributes -shr 16) -band 0xF000
                if ($unixMode -eq 0xA000 -or ($entry.ExternalAttributes -band 0x400) -ne 0) {
                    throw "Wheel entry is a link or reparse point: $name"
                }
                if (-not $explicitEntries.Add($relative)) {
                    throw "Duplicate or case-colliding wheel entry: $name"
                }
                for ($index = 0; $index -lt $segments.Length; $index++) {
                    $part = ($segments[0..$index] -join '/')
                    $kind = $(if ($index -lt $segments.Length - 1 -or $isDirectory) { 'directory' } else { 'file' })
                    $identity = $kind + ':' + $part
                    if ($paths.ContainsKey($part) -and $paths[$part] -cne $identity) {
                        throw "Colliding wheel file/directory path: $name"
                    }
                    $paths[$part] = $identity
                }
                if ($isDirectory) { continue }
                # Name-based PE rule: a normal wheel ships extension modules (.pyd)
                # inside its package folders and bundled DLLs in a top-level *.libs
                # directory (auditwheel layout), plus scripts metadata under
                # *.dist-info. Anything else is refused by name: no .exe anywhere,
                # and no PE at the archive root or inside dist-info metadata.
                $extension = [IO.Path]::GetExtension($relative).ToLowerInvariant()
                if ($extension -eq '.exe') {
                    throw "Wheel must not contain an executable by name: $name"
                }
                if (($extension -eq '.dll' -or $extension -eq '.pyd') -and
                    ($segments.Length -lt 2 -or
                     $segments[0].EndsWith('.dist-info', [StringComparison]::OrdinalIgnoreCase))) {
                    throw "Unexpected PE file location (only package folders and *.libs directories may hold binaries): $name"
                }
                $stream = $entry.Open()
                try { $hash = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '').ToLowerInvariant() }
                finally { $stream.Dispose() }
                $files.Add($relative, $hash)
                if ([IO.Path]::GetExtension($relative).ToLowerInvariant() -in @('.exe', '.dll', '.pyd')) {
                    $peFiles.Add($relative, $hash)
                }
            }
        } finally { $archive.Dispose(); $memory.Dispose() }
        if ($files.Count -eq 0) { throw 'Wheel archive contains no files' }
        return [pscustomobject]@{ Files=$files; PeFiles=$peFiles; ArchiveBytes=$archiveBytes }
    } finally { $sha.Dispose() }
}

function Assert-WheelInventory {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)]$Inventory
    )
    # $Inventory may be one inventory or an array of them; several pinned wheels
    # extract into the same site-packages root, so the disk must equal their union.
    # The outer @() matters: Windows PowerShell 5.1 gives a lone object no Count.
    $inventories = @(@($Inventory) | Where-Object { $null -ne $_ })
    if ($inventories.Count -eq 0) { throw 'Assert-WheelInventory requires at least one wheel inventory' }
    $expected = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    foreach ($single in $inventories) {
        foreach ($member in @($single.Files.Keys)) {
            if ($expected.ContainsKey($member)) {
                throw "Colliding wheel member across inventories: $member"
            }
            $expected[$member] = $single.Files[$member]
        }
    }
    $actual = @(Get-UnlinkedFiles -Root $Root)
    if ($actual.Count -ne $expected.Count) { throw 'Extracted wheel inventory count differs' }
    foreach ($entry in $actual) {
        if (-not $expected.ContainsKey($entry.RelativePath)) {
            throw "Unexpected extracted wheel file: $($entry.RelativePath)"
        }
        $hash = (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($hash -cne $expected[$entry.RelativePath]) {
            throw "Extracted wheel file changed: $($entry.RelativePath)"
        }
    }
}

function Assert-WheelLicenseFiles {
    param(
        [Parameter(Mandatory = $true)]$Inventory,
        [Parameter(Mandatory = $true)][string]$PackageName,
        [Parameter(Mandatory = $true)][string]$Version
    )
    # Every pinned wheel must ship its own licence files inside the bundle. Newer
    # wheels (Pillow) keep them in <distribution>-<version>.dist-info/licenses/,
    # older ones (NumPy 2.3) directly in dist-info. For NumPy the file also lists
    # the licences of the OpenBLAS, LAPACK and GCC runtime parts bundled in
    # numpy.libs/, so the notices can truthfully say they ship inside the bundle.
    $prefix = "$($PackageName.ToLowerInvariant())-$Version.dist-info/".ToLowerInvariant()
    $licenseFiles = @($Inventory.Files.Keys | Where-Object {
            $member = $_.ToLowerInvariant()
            $member.StartsWith($prefix + 'license', [StringComparison]::Ordinal) -or
            ($member.StartsWith($prefix + 'licenses/', [StringComparison]::Ordinal) -and
             [IO.Path]::GetFileName($member).StartsWith('license', [StringComparison]::Ordinal))
        })
    if ($licenseFiles.Count -eq 0) {
        throw "Wheel for $PackageName $Version ships no LICENSE file under $prefix"
    }
    return $licenseFiles
}

function Invoke-BundledPython {
    param(
        [Parameter(Mandatory = $true)][string]$Python,
        [Parameter(Mandatory = $true)][string]$SitePackagesRoot,
        [Parameter(Mandatory = $true)][string]$Code
    )
    # -I ignores PYTHONPATH, the user's packages and the current folder, so the
    # bundled folder has to be added by hand, as studio_bridge.py does.
    # The path travels as an argument, because quoting it inside the code is fragile.
    & $Python -I -B -c ('import sys; sys.path.insert(0, sys.argv[1]); ' + $Code) $SitePackagesRoot
    if ($LASTEXITCODE) { throw "Bundled Python package check failed (exit $LASTEXITCODE)" }
}

function Test-BundledPythonPackages {
    param(
        [Parameter(Mandatory = $true)][string]$Python,
        [Parameter(Mandatory = $true)][string]$SitePackagesRoot,
        [Parameter(Mandatory = $true)][object[]]$Wheels
    )
    foreach ($wheel in $Wheels) {
        $module = $wheel.Pin.ModuleName
        # Checking where the module came from stops a copy elsewhere on the build PC from passing.
        Invoke-BundledPython -Python $Python -SitePackagesRoot $SitePackagesRoot -Code (@(
                'import os'
                "import $module"
                "assert $module.__version__ == '$($wheel.Pin.Version)', $module.__version__"
                "assert os.path.samefile(os.path.dirname(os.path.dirname($module.__file__)), sys.argv[1]), $module.__file__"
            ) -join '; ')
    }
}

function Assert-ModToolsPeFiles {
    param(
        [Parameter(Mandatory = $true)][string]$PublishDirectory,
        [System.Collections.Generic.Dictionary[string,string]]$VerifiedPeHashes
    )
    $fullRoot = [IO.Path]::GetFullPath($PublishDirectory)
    $toolsRoot = Join-Path $fullRoot 'Tools/ModTools'
    if (-not (Test-Path -LiteralPath $toolsRoot)) { return }
    $prefix = $fullRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    foreach ($path in @(Get-PeFiles -Root $toolsRoot)) {
        $relative = $path.Substring($prefix.Length).Replace('\', '/')
        if ($null -eq $VerifiedPeHashes -or -not $VerifiedPeHashes.ContainsKey($relative)) {
            throw "Unverified PE in Mod Tools: $relative"
        }
        $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($hash -cne $VerifiedPeHashes[$relative]) { throw "Verified Mod Tools PE changed: $relative" }
    }
}

function Write-WheelInnoInclude {
    param(
        [Parameter(Mandatory = $true)][string]$PublishDirectory,
        [Parameter(Mandatory = $true)]$Inventory,
        [Parameter(Mandatory = $true)][string]$IncludePath
    )
    # $Inventory may be one inventory or an array; every member of every pinned
    # wheel gets one explicit Source line, so the installer installs each file and
    # the uninstaller removes exactly that accounted inventory.
    # The outer @() matters: Windows PowerShell 5.1 gives a lone object no Count.
    $inventories = @(@($Inventory) | Where-Object { $null -ne $_ })
    if ($inventories.Count -eq 0) { throw 'Write-WheelInnoInclude requires at least one wheel inventory' }
    $names = New-Object 'System.Collections.Generic.List[string]'
    $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($single in $inventories) {
        foreach ($member in @($single.Files.Keys)) {
            if (-not $seen.Add($member)) {
                throw "Colliding wheel member across inventories: $member"
            }
            $names.Add($member)
        }
    }
    $sorted = [string[]]$names
    [Array]::Sort($sorted, [StringComparer]::Ordinal)
    $lines = [Collections.Generic.List[string]]::new()
    foreach ($name in $sorted) {
        $relative = 'Tools\ModTools\site-packages\' + $name.Replace('/', '\')
        $source = (Join-Path $PublishDirectory $relative).Replace('"', '""').Replace('{', '{{')
        $destination = '{app}\' + [IO.Path]::GetDirectoryName($relative)
        $lines.Add('Source: "' + $source + '"; DestDir: "' + $destination + '"; Flags: ignoreversion')
    }
    [IO.File]::WriteAllText($IncludePath, ($lines -join "`r`n") + "`r`n", [Text.UTF8Encoding]::new($false))
}

function Invoke-ApplicationSigning {
    param(
        [Parameter(Mandatory = $true)][string]$PublishDirectory,
        [System.Collections.Generic.Dictionary[string,string]]$VerifiedPeHashes,
        $WheelInventory,
        [string]$SitePackagesRoot,
        [Parameter(Mandatory = $true)][string]$SignScript,
        [Parameter(Mandatory = $true)][string]$WindowsSignTool,
        [Parameter(Mandatory = $true)][string]$SigningDlib,
        [Parameter(Mandatory = $true)][string]$SigningMetadata,
        [Parameter(Mandatory = $true)][string]$ReceiptPath
    )
    $expectedSitePackagesRoot = [IO.Path]::GetFullPath((Join-Path $PublishDirectory 'Tools/ModTools/site-packages')).TrimEnd('\', '/')
    # Several pinned wheels share one site-packages root; $WheelInventory may be
    # one inventory or an array of them, all verified against that single root.
    # The outer @() matters: Windows PowerShell 5.1 gives a lone object no Count.
    $wheelInventories = @(@($WheelInventory) | Where-Object { $null -ne $_ })
    $hasWheelInventory = $wheelInventories.Count -gt 0
    $hasSitePackagesRoot = -not [string]::IsNullOrEmpty($SitePackagesRoot)
    if ($hasWheelInventory) {
        if ([string]::IsNullOrWhiteSpace($SitePackagesRoot)) {
            throw 'WheelInventory requires a non-empty SitePackagesRoot'
        }
        $resolvedSitePackagesRoot = [IO.Path]::GetFullPath($SitePackagesRoot).TrimEnd('\', '/')
        if (-not $resolvedSitePackagesRoot.Equals($expectedSitePackagesRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw "SitePackagesRoot must match staged site-packages path: $expectedSitePackagesRoot"
        }
    } elseif ($hasSitePackagesRoot) {
        throw 'SitePackagesRoot requires a matching WheelInventory'
    }
    $assertStagedSitePackages = {
        if ($hasWheelInventory) {
            Assert-WheelInventory -Root $expectedSitePackagesRoot -Inventory $wheelInventories
        } else {
            Assert-UnlinkedPath -Path $expectedSitePackagesRoot -IncludeParents
            if ([IO.Directory]::Exists($expectedSitePackagesRoot) -or [IO.File]::Exists($expectedSitePackagesRoot)) {
                throw "Staged site-packages directory requires WheelInventory and SitePackagesRoot: $expectedSitePackagesRoot"
            }
        }
    }
    & $assertStagedSitePackages
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $VerifiedPeHashes
    $excludedPrefixes = @('NativePreview', 'Tools/PlannerPython', 'Tools/ModTools') | ForEach-Object {
        [IO.Path]::GetFullPath((Join-Path $PublishDirectory $_)).TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    }
    $peFiles = @(Get-PeFiles -Root $PublishDirectory | Where-Object {
        $path = $_
        $excluded = $false
        foreach ($prefix in $excludedPrefixes) {
            if ($path.StartsWith($prefix, [StringComparison]::OrdinalIgnoreCase)) { $excluded = $true }
        }
        -not $excluded
    })
    $global:LASTEXITCODE = 0
    & $SignScript -File $peFiles -SignTool $WindowsSignTool -Dlib $SigningDlib -Metadata $SigningMetadata -ReceiptPath $ReceiptPath
    if ($global:LASTEXITCODE -ne 0) { throw 'Application signing failed' }
    & $assertStagedSitePackages
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $VerifiedPeHashes
}

function Assert-InstallerStudioReceipt {
    param(
        [Parameter(Mandatory = $true)]$Receipt,
        [Parameter(Mandatory = $true)][bool]$IncludeModStudio
    )
    foreach ($field in @('mod_studio_included', 'mod_tools_included')) {
        $property = $Receipt.PSObject.Properties[$field]
        if ($null -eq $property -or $property.Value -isnot [bool] -or $property.Value -ne $IncludeModStudio) {
            throw "Installer receipt does not match requested Studio state: $field"
        }
    }
}

function Resolve-RuntimeRelativeFile {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$RelativePath
    )

    if ([string]::IsNullOrWhiteSpace($RelativePath)) {
        throw 'Native preview relative path cannot be empty'
    }
    if ($RelativePath.Contains('\') -or $RelativePath.Contains(':') -or
        $RelativePath.StartsWith('/') -or $RelativePath.EndsWith('/')) {
        throw "Invalid native preview relative path: $RelativePath"
    }
    foreach ($segment in $RelativePath.Split('/')) {
        if (-not $segment -or $segment -eq '.' -or $segment -eq '..') {
            throw "Invalid native preview relative path segment: $RelativePath"
        }
    }

    $fullRoot = [IO.Path]::GetFullPath($Root)
    $prefix = $fullRoot.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $candidate = [IO.Path]::GetFullPath((Join-Path $fullRoot ($RelativePath.Replace('/', '\'))))
    if (-not $candidate.StartsWith($prefix, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Native preview path escapes runtime root: $RelativePath"
    }
    return $candidate
}

function Test-NativePreviewPins {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [switch]$RequireExactClosure,
        [string[]]$IgnoreRelativePaths = @()
    )

    $fullRoot = [IO.Path]::GetFullPath($Root)
    Assert-UnlinkedPath -Path $fullRoot -IncludeParents
    $manifestPath = Join-Path $fullRoot 'runtime.json'
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        throw "Missing Native preview runtime.json: $manifestPath"
    }
    Assert-UnlinkedPath -Path $manifestPath

    $manifest = [System.IO.File]::ReadAllText($manifestPath) | ConvertFrom-Json
    if ($manifest.schema_version -ne 2 -or $manifest.engine -ne 'mw3-re') {
        throw 'The Native preview needs an MW3-RE schema 2 runtime.json'
    }
    if (-not $manifest.roles -or [string]::IsNullOrWhiteSpace([string]$manifest.roles.executable)) {
        throw 'Native preview runtime.json is missing roles.executable'
    }
    if (-not $manifest.files -or @($manifest.files.PSObject.Properties).Count -eq 0) {
        throw 'Native preview runtime.json contains no pinned files'
    }

    $execRel = [string]$manifest.roles.executable
    if ([IO.Path]::GetExtension($execRel).ToLowerInvariant() -ne '.exe') {
        throw "Native preview roles.executable must reference a .exe binary: $execRel"
    }
    $null = Resolve-RuntimeRelativeFile -Root $fullRoot -RelativePath $execRel
    $hasExecPin = $false

    $aliases = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $declaredSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)

    foreach ($entry in $manifest.files.PSObject.Properties) {
        $rel = [string]$entry.Name
        if ($rel.Equals('runtime.json', [System.StringComparison]::OrdinalIgnoreCase) -or -not $aliases.Add($rel)) {
            throw "Native preview runtime.json contains a self-pin or case-alias key: $rel"
        }
        $null = $declaredSet.Add($rel)
        if ($rel -ceq $execRel) {
            $hasExecPin = $true
        }

        $filePath = Resolve-RuntimeRelativeFile -Root $fullRoot -RelativePath $rel
        if (-not (Test-Path -LiteralPath $filePath -PathType Leaf)) {
            throw "Native preview pinned file is missing: $rel"
        }
        Assert-UnlinkedPath -Path $filePath -IncludeParents

        $expectedBytes = [long]$entry.Value.bytes
        $expectedSha = ([string]$entry.Value.sha256).ToLowerInvariant()
        $actualBytes = (Get-Item -LiteralPath $filePath -Force).Length
        $actualSha = (Get-FileHash -LiteralPath $filePath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualBytes -ne $expectedBytes -or $actualSha -cne $expectedSha) {
            throw "Native preview file differs from its runtime.json pin: $rel"
        }
    }

    if (-not $hasExecPin) {
        throw "Native preview roles.executable is not pinned in files: $execRel"
    }

    if ($RequireExactClosure) {
        $ignoredSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
        $null = $ignoredSet.Add('runtime.json')
        foreach ($ignored in $IgnoreRelativePaths) {
            if (-not [string]::IsNullOrWhiteSpace($ignored)) {
                $null = $ignoredSet.Add($ignored)
            }
        }

        $diskSet = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
        foreach ($item in @(Get-UnlinkedFiles -Root $fullRoot)) {
            if (-not $ignoredSet.Contains($item.RelativePath)) {
                $null = $diskSet.Add($item.RelativePath)
            }
        }

        if (-not $diskSet.SetEquals($declaredSet)) {
            $extra = @($diskSet | Where-Object { -not $declaredSet.Contains($_) })
            $missing = @($declaredSet | Where-Object { -not $diskSet.Contains($_) })
            throw "Native preview closure mismatch (extra=[$($extra -join ', ')], missing=[$($missing -join ', ')])"
        }
    }
}

function Test-NativePreviewSignedState {
    param(
        [Parameter(Mandatory = $true)][string]$Root
    )

    Test-NativePreviewPins -Root $Root -RequireExactClosure

    $fullRoot = [IO.Path]::GetFullPath($Root)
    $peFiles = @(Get-PeFiles -Root $fullRoot)
    if ($peFiles.Count -eq 0) {
        return $false
    }
    foreach ($peFile in $peFiles) {
        if (-not (Test-ValidTimestampedSignature -Path $peFile)) {
            return $false
        }
    }

    $manifest = [System.IO.File]::ReadAllText((Join-Path $fullRoot 'runtime.json')) | ConvertFrom-Json
    if (-not $manifest.provenance -or -not $manifest.provenance.build_id) {
        return $false
    }
    $execPath = Resolve-RuntimeRelativeFile -Root $fullRoot -RelativePath ([string]$manifest.roles.executable)
    $execSha256 = (Get-FileHash -LiteralPath $execPath -Algorithm SHA256).Hash.ToLowerInvariant()
    $expectedBuildId = 'mw3-re-' + $execSha256
    return ([string]$manifest.provenance.build_id -ceq $expectedBuildId)
}

function Test-PathsOverlap {
    param(
        [Parameter(Mandatory = $true)][string]$First,
        [Parameter(Mandatory = $true)][string]$Second
    )

    $a = [IO.Path]::GetFullPath($First).TrimEnd('\', '/')
    $b = [IO.Path]::GetFullPath($Second).TrimEnd('\', '/')
    $sep = [IO.Path]::DirectorySeparatorChar
    if ($a.Equals($b, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    if ($a.StartsWith($b + $sep, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    if ($b.StartsWith($a + $sep, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    return $false
}

function Invoke-NativePreviewVerifier {
    param(
        [Parameter(Mandatory = $true)][string]$ProjectPath,
        [Parameter(Mandatory = $true)][string]$BaseOutputPathNormalized,
        [Parameter(Mandatory = $true)][string]$RuntimeDirectory
    )

    & dotnet run --project $ProjectPath -c Release "--property:BaseOutputPath=$BaseOutputPathNormalized" -- --verify-native-preview $RuntimeDirectory
    if ($LASTEXITCODE -ne 0) {
        throw "LauncherChecks --verify-native-preview failed for $RuntimeDirectory (exit $LASTEXITCODE)"
    }
}
