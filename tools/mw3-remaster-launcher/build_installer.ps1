param(
    [string]$Compiler = '',
    [string]$OutputDirectory = '',
    [string]$PublishDirectory = '',
    [string]$UpdateTrust = '',
    [string]$InstallerVersion = '1.0.28-preview',
    [string]$PreparationBundle = '',
    # MW3-RE Native preview runtime staged by tools/remaster-launcher/stage_mw3_re_runtime.py.
    [string]$NativePreviewDirectory = '',
    [switch]$NativePreviewUpgradeOnly,
    [string]$PlannerPythonArchive = '',
    [string]$WindowsSignTool = '',
    [string]$SigningDlib = '',
    [string]$SigningMetadata = '',
    [string]$InstallerId = '6B5D7A9E-3D8B-4C2E-99F1-23F7E5A4B101',
    [switch]$IncludeModStudio = $true,
    [string]$PillowWheel = '',
    # Mech3AX v0.7.0-rc3 ships with the Mod Tools; the release inputs are the original
    # archive, its source ZIP and its library notices, all pinned in mech3ax.json.
    [string]$Mech3AxArchive = '',
    [string]$Mech3AxSource = '',
    [string]$Mech3AxNotices = ''
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'native_preview_helpers.ps1')

function Get-DirectoryFileHashes {
    param(
        [Parameter(Mandatory = $true)][string]$Root
    )

    # Ordinal, case-sensitive keys: a case-only rename of a launcher file must be
    # detected as a removal plus an addition, not silently accepted.
    $hashes = [System.Collections.Generic.Dictionary[string,string]]::new(
        [System.StringComparer]::Ordinal)
    foreach ($entry in @(Get-UnlinkedFiles -Root $Root)) {
        $sha256 = (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256).Hash
        $hashes[$entry.RelativePath] = $sha256.ToLowerInvariant()
    }
    return $hashes
}

function Assert-LauncherPublishUnchanged {
    param(
        [Parameter(Mandatory = $true)]
        [System.Collections.Generic.Dictionary[string,string]]$BeforeHashes,
        [Parameter(Mandatory = $true)][string]$PublishDirectory,
        [Parameter(Mandatory = $true)][string]$AllowedNewPrefix
    )

    $afterHashes = Get-DirectoryFileHashes -Root $PublishDirectory
    foreach ($relativePath in $BeforeHashes.Keys) {
        if (-not $afterHashes.ContainsKey($relativePath)) {
            throw "Mod Studio publish removed a launcher file: $relativePath"
        }
        if ($afterHashes[$relativePath] -cne $BeforeHashes[$relativePath]) {
            throw "Mod Studio publish modified a launcher file: $relativePath"
        }
    }
    foreach ($relativePath in $afterHashes.Keys) {
        $isNew = -not $BeforeHashes.ContainsKey($relativePath)
        $isAllowed = $relativePath.StartsWith(
            $AllowedNewPrefix,
            [System.StringComparison]::OrdinalIgnoreCase
        )
        if ($isNew -and -not $isAllowed) {
            throw "Mod Studio publish added a file outside ${AllowedNewPrefix}: $relativePath"
        }
    }
}

function Get-ModStudioVersion {
    param(
        [Parameter(Mandatory = $true)][string]$ProjectPath
    )

    [xml]$projectXml = Get-Content -LiteralPath $ProjectPath -Raw
    $version = ''
    foreach ($group in @($projectXml.Project.PropertyGroup)) {
        if ($group -and $group.Version) {
            $candidate = ([string]$group.Version).Trim()
            if ($candidate) {
                $version = $candidate
                break
            }
        }
    }
    if ($version -notmatch '^\d+\.\d+\.\d+(-[a-zA-Z0-9.]+)?$') {
        throw "Invalid or missing <Version> in Mod Studio project: $ProjectPath"
    }
    return $version
}

function Get-PillowPin {
    param(
        [Parameter(Mandatory = $true)][string]$RequirementsPath
    )

    if (-not (Test-Path -LiteralPath $RequirementsPath -PathType Leaf)) {
        throw "Missing Mod Tools requirements file: $RequirementsPath"
    }

    # Join backslash-continued lines after stripping comments, matching pip's requirement syntax.
    $logicalLines = New-Object 'System.Collections.Generic.List[string]'
    $buffer = ''
    foreach ($rawLine in @(Get-Content -LiteralPath $RequirementsPath)) {
        $withoutComment = ($rawLine -replace '#.*$', '').Trim()
        if (-not $withoutComment) {
            continue
        }
        if ($withoutComment.EndsWith('\')) {
            $continued = $withoutComment.Substring(0, $withoutComment.Length - 1).TrimEnd()
            $buffer = ($buffer + ' ' + $continued).Trim()
            continue
        }
        $fullLine = ($buffer + ' ' + $withoutComment).Trim()
        $logicalLines.Add($fullLine)
        $buffer = ''
    }
    if ($buffer) {
        $logicalLines.Add($buffer)
    }

    $pillowLines = @($logicalLines | Where-Object { $_ -match '^Pillow==' })
    if ($pillowLines.Count -ne 1) {
        throw "Expected exactly one Pillow== requirement in $RequirementsPath"
    }
    $requirement = $pillowLines[0]
    if (-not ($requirement -match '^Pillow==([0-9]+(?:\.[0-9]+)+)\b')) {
        throw "Could not parse pinned Pillow version in $RequirementsPath"
    }
    $version = $Matches[1]

    $hashes = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    foreach ($match in [regex]::Matches($requirement, '--hash=sha256:([0-9a-fA-F]{64})\b')) {
        $null = $hashes.Add($match.Groups[1].Value.ToLowerInvariant())
    }
    if ($hashes.Count -eq 0) {
        throw "No SHA-256 hashes found for Pillow $version in $RequirementsPath"
    }

    return [pscustomobject]@{
        Version   = $version
        WheelName = "pillow-$version-cp314-cp314-win_amd64.whl"
        Hashes    = $hashes
    }
}

function Resolve-PillowWheel {
    param(
        [Parameter(Mandatory = $true)]$PillowPin,
        [Parameter(Mandatory = $true)][string]$DownloadDirectory,
        [string]$WheelPath = ''
    )

    if ($WheelPath) {
        $resolvedWheel = [IO.Path]::GetFullPath($WheelPath)
        if (-not (Test-Path -LiteralPath $resolvedWheel -PathType Leaf)) {
            throw "Supplied Pillow wheel does not exist: $resolvedWheel"
        }
        Assert-UnlinkedPath -Path $resolvedWheel -IncludeParents
        $actualFileName = [IO.Path]::GetFileName($resolvedWheel)
        if ($actualFileName -ine $PillowPin.WheelName) {
            throw "Expected Pillow wheel $($PillowPin.WheelName), got: $actualFileName"
        }
        $actualHash = (
            Get-FileHash -LiteralPath $resolvedWheel -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        if (-not $PillowPin.Hashes.Contains($actualHash)) {
            throw "Supplied Pillow wheel differs from its pinned SHA-256: $resolvedWheel"
        }
        return [pscustomobject]@{
            Path   = $resolvedWheel
            Sha256 = $actualHash
        }
    }

    # Windows PowerShell 5.1 can default to legacy TLS; PyPI requires TLS 1.2 or newer.
    if ($PSVersionTable.PSVersion.Major -lt 6) {
        [Net.ServicePointManager]::SecurityProtocol = (
            [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
        )
    }

    $metadataUrl = "https://pypi.org/pypi/pillow/$($PillowPin.Version)/json"
    $metadata = Invoke-RestMethod -Uri $metadataUrl
    $wheelEntries = @($metadata.urls | Where-Object {
            $_.packagetype -eq 'bdist_wheel' -and $_.filename -ceq $PillowPin.WheelName
        })
    if ($wheelEntries.Count -ne 1) {
        $wheelName = $PillowPin.WheelName
        throw "PyPI metadata for Pillow $($PillowPin.Version) did not list a unique $wheelName"
    }
    $wheelUrl = [string]$wheelEntries[0].url
    $expectedHost = 'https://files.pythonhosted.org/'
    if (-not $wheelUrl.StartsWith($expectedHost, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Unexpected Pillow wheel download URL: $wheelUrl"
    }
    $expectedHash = ([string]$wheelEntries[0].digests.sha256).ToLowerInvariant()
    if (-not $PillowPin.Hashes.Contains($expectedHash)) {
        $wheelName = $PillowPin.WheelName
        throw "PyPI SHA-256 for $wheelName is not pinned in tools/release/mod-tools-requirements.txt"
    }

    $downloadedWheel = Join-Path $DownloadDirectory $PillowPin.WheelName
    Invoke-WebRequest -Uri $wheelUrl -OutFile $downloadedWheel
    $actualHash = (
        Get-FileHash -LiteralPath $downloadedWheel -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    if ($actualHash -cne $expectedHash) {
        throw "Downloaded $($PillowPin.WheelName) differs from its pinned SHA-256"
    }
    return [pscustomobject]@{
        Path   = $downloadedWheel
        Sha256 = $actualHash
    }
}

function Expand-WheelArchive {
    param(
        [Parameter(Mandatory = $true)][string]$WheelPath,
        [Parameter(Mandatory = $true)][string]$Destination,
        $Inventory
    )
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    if ($null -eq $Inventory) {
        $hash = (Get-FileHash -LiteralPath $WheelPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $Inventory = Get-WheelInventory -WheelPath $WheelPath -ExpectedSha256 $hash
    }
    $destFull = [IO.Path]::GetFullPath($Destination)
    Assert-UnlinkedPath -Path $destFull -IncludeParents
    if (Test-Path -LiteralPath $destFull) { throw "Wheel extraction target already exists: $destFull" }
    [IO.Directory]::CreateDirectory($destFull) | Out-Null
    $memory = [IO.MemoryStream]::new($Inventory.ArchiveBytes, $false)
    $archive = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Read)
    try {
        foreach ($entry in $archive.Entries) {
            if ($entry.FullName.EndsWith('/')) { continue }
            # Inventory validation rejected every unsafe/colliding archive path before any writes.
            if (-not $Inventory.Files.ContainsKey($entry.FullName)) { throw 'Wheel snapshot does not match inventory' }
            $target = Join-Path $destFull $entry.FullName.Replace('/', '\')
            [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target)) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $false)
        }
    } finally { $archive.Dispose(); $memory.Dispose() }
    Assert-WheelInventory -Root $destFull -Inventory $Inventory
}

function Copy-ModToolsFiles {
    param(
        [Parameter(Mandatory = $true)][string]$RepoRoot,
        [Parameter(Mandatory = $true)][string]$ManifestPath,
        [Parameter(Mandatory = $true)][string]$Destination
    )

    if (-not (Test-Path -LiteralPath $ManifestPath -PathType Leaf)) {
        throw "Missing Mod Tools file manifest: $ManifestPath"
    }
    $manifest = [IO.File]::ReadAllText($ManifestPath) | ConvertFrom-Json
    if ($manifest.schema_version -ne 1 -or -not $manifest.files -or @($manifest.files).Count -eq 0) {
        throw "Unsupported or empty Mod Tools file manifest: $ManifestPath"
    }

    $repoFull = [IO.Path]::GetFullPath($RepoRoot)
    $repoPrefix = $repoFull.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar
    $destFull = [IO.Path]::GetFullPath($Destination)
    Assert-UnlinkedPath -Path $destFull -IncludeParents
    if (Test-Path -LiteralPath $destFull) {
        throw "Mod Tools destination already exists: $destFull"
    }
    New-Item -ItemType Directory -Path $destFull | Out-Null
    $destPrefix = $destFull.TrimEnd('\', '/') + [IO.Path]::DirectorySeparatorChar

    $seenFiles = [System.Collections.Generic.HashSet[string]]::new(
        [System.StringComparer]::OrdinalIgnoreCase
    )
    foreach ($rawPath in @($manifest.files)) {
        $rel = [string]$rawPath
        if ([string]::IsNullOrWhiteSpace($rel) -or $rel.Contains('\') -or
            $rel.Contains(':') -or $rel.StartsWith('/') -or $rel.EndsWith('/')) {
            throw "Invalid Mod Tools manifest path: $rel"
        }
        foreach ($segment in $rel.Split('/')) {
            if (-not $segment -or $segment -eq '.' -or $segment -eq '..') {
                throw "Invalid Mod Tools manifest path segment: $rel"
            }
        }
        if (-not $seenFiles.Add($rel)) {
            throw "Duplicate or case-colliding Mod Tools manifest entry: $rel"
        }

        $sourcePath = [IO.Path]::GetFullPath((Join-Path $repoFull ($rel.Replace('/', '\'))))
        $escapesRepo = -not $sourcePath.StartsWith(
            $repoPrefix,
            [System.StringComparison]::OrdinalIgnoreCase
        )
        if ($escapesRepo) {
            throw "Mod Tools manifest path escapes repository root: $rel"
        }
        if (-not (Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
            throw "Missing Mod Tools file from manifest: $rel"
        }
        Assert-UnlinkedPath -Path $sourcePath

        $targetPath = [IO.Path]::GetFullPath((Join-Path $destFull ($rel.Replace('/', '\'))))
        $escapesDest = -not $targetPath.StartsWith(
            $destPrefix,
            [System.StringComparison]::OrdinalIgnoreCase
        )
        if ($escapesDest) {
            throw "Mod Tools destination escapes Tools/ModTools: $rel"
        }
        $targetDir = [IO.Path]::GetDirectoryName($targetPath)
        if (-not (Test-Path -LiteralPath $targetDir -PathType Container)) {
            [IO.Directory]::CreateDirectory($targetDir) | Out-Null
        }
        [IO.File]::Copy($sourcePath, $targetPath, $false)
    }
}

function Write-ModToolsVersionManifest {
    param(
        [Parameter(Mandatory = $true)][string]$ModToolsRoot,
        [Parameter(Mandatory = $true)][string]$ToolsVersion,
        [Parameter(Mandatory = $true)][string]$MinModStudioVersion,
        [Parameter(Mandatory = $true)][string]$PillowVersion,
        [Parameter(Mandatory = $true)][string]$PillowWheelSha256
    )

    $files = [ordered]@{}
    foreach ($entry in @(Get-UnlinkedFiles -Root $ModToolsRoot)) {
        $sha256 = (Get-FileHash -LiteralPath $entry.FullName -Algorithm SHA256).Hash
        $files[$entry.RelativePath] = [ordered]@{
            bytes  = (Get-Item -LiteralPath $entry.FullName -Force).Length
            sha256 = $sha256.ToLowerInvariant()
        }
    }

    # Future independent mod-tools updates (#904) read this manifest before replacing Tools/ModTools.
    $versionManifest = [ordered]@{
        schema_version         = 1
        tools_version          = $ToolsVersion
        min_mod_studio_version = $MinModStudioVersion
        pillow_version         = $PillowVersion
        pillow_wheel_sha256    = $PillowWheelSha256
        files                  = $files
    }
    $manifestJson = ($versionManifest | ConvertTo-Json -Depth 5) + "`n"
    $manifestPath = Join-Path $ModToolsRoot 'tools-version.json'
    [IO.File]::WriteAllText($manifestPath, $manifestJson, [Text.UTF8Encoding]::new($false))
}

function Write-Mech3AxInnoInclude {
    param(
        [Parameter(Mandatory = $true)][string]$ModToolsRoot,
        [Parameter(Mandatory = $true)][string]$IncludePath
    )
    # One explicit Source line per staged file, so a missing Mech3AX file is a compile error.
    $stageRoot = Join-Path $ModToolsRoot 'third-party\mech3ax'
    $lines = [Collections.Generic.List[string]]::new()
    foreach ($entry in @(Get-UnlinkedFiles -Root $stageRoot)) {
        $inside = 'third-party\mech3ax\' + $entry.RelativePath.Replace('/', '\')
        $source = (Join-Path $ModToolsRoot $inside).Replace('"', '""').Replace('{', '{{')
        $lines.Add('Source: "' + $source + '"; DestDir: "{app}\Tools\ModTools\third-party\mech3ax"; ' +
            'Flags: ignoreversion')
    }
    [IO.File]::WriteAllText($IncludePath, ($lines -join "`r`n") + "`r`n", [Text.UTF8Encoding]::new($false))
}

function Assert-StagedMech3Ax {
    param(
        [Parameter(Mandatory = $true)][string]$BundledPython,
        [Parameter(Mandatory = $true)][string]$PackageScript,
        [Parameter(Mandatory = $true)][string]$StageFolder
    )
    $lines = & $BundledPython -I -B $PackageScript 'verify' '--folder' $StageFolder
    if ($LASTEXITCODE) {
        throw "Staged Mech3AX folder verification failed (exit $LASTEXITCODE): $($lines -join "`n")"
    }
}

if ($MyInvocation.InvocationName -ne '.') {
    if ([string]::IsNullOrWhiteSpace($Compiler) -or [string]::IsNullOrWhiteSpace($OutputDirectory)) {
        throw 'Specify -Compiler and -OutputDirectory'
    }
    $Compiler = [IO.Path]::GetFullPath($Compiler)
    if ($PreparationBundle -and $NativePreviewDirectory) { throw 'Choose source preparation or the MW3-RE runtime, not both' }
    if ($NativePreviewUpgradeOnly -and !$NativePreviewDirectory) { throw 'An in-place MW3-RE update requires a staged runtime' }
    if ($NativePreviewUpgradeOnly -and -not $PSBoundParameters.ContainsKey('IncludeModStudio')) { $IncludeModStudio = $false }
    if ($IncludeModStudio -and $NativePreviewUpgradeOnly) { throw 'Cannot combine -IncludeModStudio with -NativePreviewUpgradeOnly' }
    if ($PillowWheel -and !$IncludeModStudio) { throw 'Supply -IncludeModStudio when providing -PillowWheel' }
    foreach ($mech3axInput in @($Mech3AxArchive, $Mech3AxSource, $Mech3AxNotices)) {
        if ($mech3axInput -and !$IncludeModStudio) {
            throw 'Supply -IncludeModStudio when providing Mech3AX inputs'
        }
    }
    if (!(Test-Path -LiteralPath $Compiler -PathType Leaf)) { throw 'Select an installed Inno Setup ISCC.exe compiler. No compiler is downloaded or installed by this build.' }
    if ($IncludeModStudio -and (-not $Mech3AxArchive -or -not $Mech3AxSource -or
            -not $Mech3AxNotices)) {
        throw 'IncludeModStudio requires -Mech3AxArchive, -Mech3AxSource and -Mech3AxNotices: ' +
            'the original Mech3AX archive, its source ZIP and its library notices'
    }
    foreach ($mech3axInput in @($Mech3AxArchive, $Mech3AxSource, $Mech3AxNotices)) {
        if ($mech3axInput -and !(Test-Path -LiteralPath $mech3axInput -PathType Leaf)) {
            throw "Missing Mech3AX input file: $mech3axInput"
        }
    }
    if ($InstallerVersion -notmatch '^\d+\.\d+\.\d+(-[a-zA-Z0-9.]+)?$') { throw 'Invalid installer version' }
    $id = [Guid]::Parse($InstallerId).ToString().ToUpperInvariant()
    $OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
    if (Test-Path -LiteralPath $OutputDirectory) { throw 'Use a fresh installer output directory' }
    if ($WindowsSignTool -or $SigningDlib -or $SigningMetadata) {
        foreach ($signingPath in @($WindowsSignTool, $SigningDlib, $SigningMetadata)) {
            if (!$signingPath -or !(Test-Path -LiteralPath $signingPath -PathType Leaf)) { throw 'Provide all three Windows signing inputs' }
        }
    }
    New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
    # Keep release validation builds separate from a running development launcher.
    $checksOutput = (Join-Path $OutputDirectory 'checks-bin') + '/'
    if (!$PublishDirectory) {
        $PublishDirectory = Join-Path $OutputDirectory 'publish'
        & dotnet publish (Join-Path $PSScriptRoot 'MW3RemasterLauncher.csproj') -c Release -r win-x64 --self-contained true -o $PublishDirectory -v quiet
        if ($LASTEXITCODE) { throw 'Launcher publish failed' }
        & (Join-Path $PSScriptRoot 'stage_media_tools.ps1') -PublishDirectory $PublishDirectory
    }
    $PublishDirectory = [IO.Path]::GetFullPath($PublishDirectory)
    if ($UpdateTrust) {
        $trustFile = [IO.Path]::GetFullPath($UpdateTrust)
        $trustConfig = Get-Content -LiteralPath $trustFile -Raw | ConvertFrom-Json
        if (!$trustConfig.public_keys -or @($trustConfig.public_keys.PSObject.Properties).Count -eq 0) { throw 'Supply public update trust configuration' }
        foreach ($key in $trustConfig.public_keys.PSObject.Properties) {
            $publicRsa = [Security.Cryptography.RSA]::Create()
            try { $publicRsa.ImportFromPem([string]$key.Value); if ($publicRsa.KeySize -lt 3072) { throw 'Update public key is too small' } }
            finally { $publicRsa.Dispose() }
        }
        Copy-Item -LiteralPath $trustFile -Destination (Join-Path $PublishDirectory 'update-trust.json')
    }
    foreach ($name in @('Core Critical Launcher.exe', 'hostfxr.dll', 'SDL3.dll', 'SDL3-LICENSE.txt', 'Tools/Unshield/unshield.exe', 'Tools/Unshield/provenance.json')) {
        if (!(Test-Path -LiteralPath (Join-Path $PublishDirectory $name) -PathType Leaf)) { throw "Incomplete launcher publication: $name" }
    }
    # A fresh publication only: the MW3-RE runtime, planner and Mod Studio are copied in below, never reused.
    foreach ($name in @('Runtime', 'user', 'native-inputs', 'NativePreview', 'Planner', 'Benchmark', 'Tools/PlannerPython', 'ModStudio', 'Tools/ModTools')) {
        if (Test-Path -LiteralPath (Join-Path $PublishDirectory $name)) { throw "Use a fresh launcher publication; it must not already contain: $name" }
    }
    if ($NativePreviewDirectory) {
        $NativePreviewDirectory = [IO.Path]::GetFullPath($NativePreviewDirectory)
        Test-NativePreviewPins -Root $NativePreviewDirectory
        $sourceNativePreview = $NativePreviewDirectory
        if ($WindowsSignTool -and -not (Test-NativePreviewSignedState -Root $NativePreviewDirectory)) {
            $signedPreviewDir = Join-Path $OutputDirectory 'NativePreviewSigned'
            & (Join-Path $PSScriptRoot 'sign_native_preview.ps1') -RuntimeDirectory $NativePreviewDirectory -OutputDirectory $signedPreviewDir -WindowsSignTool $WindowsSignTool -SigningDlib $SigningDlib -SigningMetadata $SigningMetadata -ReceiptPath (Join-Path $OutputDirectory 'native-preview-signatures.json') -ChecksOutputDirectory $checksOutput
            $sourceNativePreview = $signedPreviewDir
        }
        Copy-UnlinkedDirectory -Source $sourceNativePreview -Destination (Join-Path $PublishDirectory 'NativePreview')
    }
    # The launcher runs this planner; it is the only producer of MW3-RE arguments.
    New-Item -ItemType Directory -Path (Join-Path $PublishDirectory 'Planner') | Out-Null
    foreach ($plannerFile in @('mw3_re_launch.py', 'build_stock_headlights.py', 'prepared_skin_packs.py', 'prepared_mech_packs.py',
            'content_capabilities.py', 'native_assets.py', 'legacy_content_capabilities.json')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot "../remaster-launcher/$plannerFile") -Destination (Join-Path $PublishDirectory "Planner/$plannerFile")
    }
    # The settings page's Run benchmark button runs this coordinator with the planner Python.
    # It holds no game data: each player's replay logs are generated from their own install.
    $benchmarkRoot = Join-Path $PublishDirectory 'Benchmark'
    New-Item -ItemType Directory -Path (Join-Path $benchmarkRoot 'fixtures') | Out-Null
    foreach ($benchmarkFile in @('player.py', 'run.py', 'freeze.py')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot "../benchmark/$benchmarkFile") -Destination (Join-Path $benchmarkRoot $benchmarkFile)
    }
    foreach ($fixture in @('suite-benchmark.json', 'scene1-c1mp1-2v2.json', 'scene2-c2mp2-4v4.json',
            'scene3-c3mp1-6v6.json', 'scene4-c4mp2-8v8.json')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot "../benchmark/fixtures/$fixture") -Destination (Join-Path $benchmarkRoot "fixtures/$fixture")
    }
    $pythonRoot = Join-Path $PublishDirectory 'Tools/PlannerPython'
    if ($NativePreviewDirectory -or $PlannerPythonArchive -or $IncludeModStudio) {
        # Windows x64 embeddable package from the official Python 3.14.10 release.
        $archivePin = '90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159'
        if (!$PlannerPythonArchive) {
            if ($PSVersionTable.PSVersion.Major -lt 6) {
                [Net.ServicePointManager]::SecurityProtocol = (
                    [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
                )
            }
            $PlannerPythonArchive = Join-Path $OutputDirectory 'python-3.14.10-embed-amd64.zip'
            Invoke-WebRequest 'https://www.python.org/ftp/python/3.14.10/python-3.14.10-embed-amd64.zip' -OutFile $PlannerPythonArchive
        }
        if ((Get-FileHash -LiteralPath $PlannerPythonArchive -Algorithm SHA256).Hash -ine $archivePin) {
            throw 'Bundled planner Python archive differs from its published SHA-256'
        }
        Expand-Archive -LiteralPath $PlannerPythonArchive -DestinationPath $pythonRoot
        $python = Join-Path $pythonRoot 'python.exe'
        & $python -I -c 'import sys, json, hashlib; assert sys.version_info[:3] == (3, 14, 10)'
        if ($LASTEXITCODE) { throw 'The bundled planner Python could not load its standard library' }
    }
    if ($NativePreviewDirectory) { Test-NativePreviewPins -Root (Join-Path $PublishDirectory 'NativePreview') }
    if ($PreparationBundle) {
        $PreparationBundle = [IO.Path]::GetFullPath($PreparationBundle)
        & dotnet run --project (Join-Path $PSScriptRoot '../mw3-remaster-launcher-tests/LauncherChecks.csproj') -c Release "--property:BaseOutputPath=$checksOutput" -- --verify-bundled-preparation $PreparationBundle
        if ($LASTEXITCODE) { throw 'Bundled source preparation signature/contract verification failed' }
        foreach ($name in @('Preparation/initial.mw3update', 'Preparation/initial.zip', 'update-trust.json')) {
            $source = Join-Path $PreparationBundle $name
            if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing signed source preparation payload: $name" }
            $target = Join-Path $PublishDirectory $name
            if (Test-Path -LiteralPath $target) { throw "Preparation publication target already exists: $name" }
            New-Item -ItemType Directory -Force -Path (Split-Path $target -Parent) | Out-Null
            Copy-Item -LiteralPath $source -Destination $target
        }
    }
    $modToolsStaged = $false
    $mech3axStaged = $false
    $mech3axPackage = ''
    $mech3axStage = ''
    $wheelInventory = $null
    $sitePackagesRoot = ''
    $wheelInclude = ''
    $verifiedPeHashes = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    if ($IncludeModStudio) {
        $repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
        $modStudioProject = Join-Path $repoRoot 'tools/core-critical-mod-studio/CoreCriticalModStudio.csproj'
        if (!(Test-Path -LiteralPath $modStudioProject -PathType Leaf)) {
            throw "Missing Mod Studio project: $modStudioProject"
        }
        $modStudioVersion = Get-ModStudioVersion -ProjectPath $modStudioProject

        # Record launcher publish hashes before publishing Mod Studio so a project reference
        # or publish target cannot overwrite or modify launcher files silently.
        $launcherHashesBefore = Get-DirectoryFileHashes -Root $PublishDirectory
        $modStudioPublish = [IO.Path]::GetFullPath((Join-Path $PublishDirectory 'ModStudio'))
        $modStudioArtifacts = Join-Path $OutputDirectory 'mod-studio-artifacts'
        & dotnet publish $modStudioProject -c Release -r win-x64 --self-contained true `
            -o $modStudioPublish --artifacts-path $modStudioArtifacts -v quiet
        if ($LASTEXITCODE) { throw 'Core Critical Mod Studio publish failed' }

        # THIRD-PARTY-NOTICES.txt is the launcher reference's file; the csproj copies the
        # Mod Studio app's own notices under the ModStudio- prefix.
        foreach ($name in @('Core Critical Mod Studio.exe', 'hostfxr.dll',
                'THIRD-PARTY-NOTICES.txt', 'ModStudio-THIRD-PARTY-NOTICES.txt')) {
            if (!(Test-Path -LiteralPath (Join-Path $modStudioPublish $name) -PathType Leaf)) {
                throw "Incomplete Mod Studio publication: $name"
            }
        }
        Assert-LauncherPublishUnchanged `
            -BeforeHashes $launcherHashesBefore `
            -PublishDirectory $PublishDirectory `
            -AllowedNewPrefix 'ModStudio/'

        $bundledPython = Join-Path $pythonRoot 'python.exe'
        if (-not (Test-Path -LiteralPath $bundledPython -PathType Leaf)) {
            throw 'Studio requires the bundled Planner Python interpreter'
        }
        $modToolsRoot = [IO.Path]::GetFullPath((Join-Path $PublishDirectory 'Tools/ModTools'))
        $manifestPath = Join-Path $repoRoot 'tools/release/mod-tools-files.json'
        $requirementsPath = Join-Path $repoRoot 'tools/release/mod-tools-requirements.txt'
        Copy-ModToolsFiles `
            -RepoRoot $repoRoot `
            -ManifestPath $manifestPath `
            -Destination $modToolsRoot

        # The Mech3AX programs ship with the tools. Stage them from the given archive
        # with the bundled Python and the pinned module, then verify the staged folder.
        $mech3axPackage = Join-Path $repoRoot 'tools/release/mech3ax_package.py'
        if (!(Test-Path -LiteralPath $mech3axPackage -PathType Leaf)) {
            throw "Missing Mech3AX packaging module: $mech3axPackage"
        }
        $mech3axStage = Join-Path $modToolsRoot 'third-party\mech3ax'
        $stageLines = & $bundledPython -I -B $mech3axPackage 'stage' `
            '--archive' $Mech3AxArchive '--source-zip' $Mech3AxSource `
            '--library-notices' $Mech3AxNotices '--output' $mech3axStage
        if ($LASTEXITCODE) {
            throw "Staging Mech3AX failed (exit $LASTEXITCODE): $($stageLines -join "`n")"
        }
        Assert-StagedMech3Ax -BundledPython $bundledPython -PackageScript $mech3axPackage `
            -StageFolder $mech3axStage
        # The two programs are third-party and are never signed or changed by us, so
        # their hashes are pinned like the wheel's PE files.
        foreach ($program in @('unzbd.exe', 'rezbd.exe')) {
            $programHash = (Get-FileHash -LiteralPath (Join-Path $mech3axStage $program) `
                -Algorithm SHA256).Hash.ToLowerInvariant()
            $verifiedPeHashes.Add('Tools/ModTools/third-party/mech3ax/' + $program, $programHash)
        }
        $mech3axInclude = Join-Path $OutputDirectory 'mod-tools-mech3ax.iss'
        Write-Mech3AxInnoInclude -ModToolsRoot $modToolsRoot -IncludePath $mech3axInclude
        $mech3axStaged = $true

        $pillowPin = Get-PillowPin -RequirementsPath $requirementsPath
        $pillowWheelInfo = Resolve-PillowWheel `
            -PillowPin $pillowPin `
            -DownloadDirectory $OutputDirectory `
            -WheelPath $PillowWheel
        $sitePackagesRoot = [IO.Path]::GetFullPath((Join-Path $modToolsRoot 'site-packages'))
        $wheelInventory = Get-WheelInventory -WheelPath $pillowWheelInfo.Path -ExpectedSha256 $pillowWheelInfo.Sha256
        Expand-WheelArchive -WheelPath $pillowWheelInfo.Path -Destination $sitePackagesRoot -Inventory $wheelInventory
        Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventory
        foreach ($relative in $wheelInventory.PeFiles.Keys) {
            $verifiedPeHashes.Add('Tools/ModTools/site-packages/' + $relative, $wheelInventory.PeFiles[$relative])
        }
        $wheelInclude = Join-Path $OutputDirectory 'mod-tools-wheel.iss'
        Write-WheelInnoInclude -PublishDirectory $PublishDirectory -Inventory $wheelInventory -IncludePath $wheelInclude

        Write-ModToolsVersionManifest `
            -ModToolsRoot $modToolsRoot `
            -ToolsVersion $InstallerVersion `
            -MinModStudioVersion $modStudioVersion `
            -PillowVersion $pillowPin.Version `
            -PillowWheelSha256 $pillowWheelInfo.Sha256

        # Pass -B so the smoke test does not leave __pycache__ files inside Tools/ModTools.
        $bridgeScript = Join-Path $modToolsRoot 'games/mw3/mod-tools/studio_bridge.py'
        $bridgeLines = & $bundledPython -I -B $bridgeScript version
        if ($LASTEXITCODE) {
            throw "Bundled studio_bridge.py version check failed (exit $LASTEXITCODE)"
        }
        $bridgeText = ($bridgeLines -join "`n").Trim()
        $bridgeInfo = $bridgeText | ConvertFrom-Json
        if (-not $bridgeInfo.ok -or ([string]$bridgeInfo.pillow -cne $pillowPin.Version)) {
            $expectedVersion = $pillowPin.Version
            throw "Bundled studio_bridge.py did not report pinned Pillow ${expectedVersion}: $bridgeText"
        }
        $modToolsStaged = $true
    }
    if ($wheelInventory) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventory }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
    if ($mech3axStaged) {
        Assert-StagedMech3Ax -BundledPython $bundledPython -PackageScript $mech3axPackage `
            -StageFolder $mech3axStage
    }
    if ($WindowsSignTool -or $SigningDlib -or $SigningMetadata) {
        Invoke-ApplicationSigning -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes `
            -WheelInventory $wheelInventory -SitePackagesRoot $sitePackagesRoot `
            -SignScript (Join-Path $PSScriptRoot 'sign_windows.ps1') `
            -WindowsSignTool $WindowsSignTool -SigningDlib $SigningDlib -SigningMetadata $SigningMetadata `
            -ReceiptPath (Join-Path $OutputDirectory 'application-signatures.json')
    }
    if ($wheelInventory) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventory }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
    if ($mech3axStaged) {
        Assert-StagedMech3Ax -BundledPython $bundledPython -PackageScript $mech3axPackage `
            -StageFolder $mech3axStage
    }
    & dotnet run --project (Join-Path $PSScriptRoot '../mw3-remaster-launcher-tests/LauncherChecks.csproj') -c Release "--property:BaseOutputPath=$checksOutput" -- --verify-media-tools (Join-Path $PublishDirectory 'Tools/Unshield')
    if ($LASTEXITCODE) { throw 'Published media extractor failed the actual launcher admission check after signing' }
    if ($NativePreviewDirectory) {
        $publishedNativePreview = Join-Path $PublishDirectory 'NativePreview'
        Test-NativePreviewPins -Root $publishedNativePreview
        & dotnet run --project (Join-Path $PSScriptRoot '../mw3-remaster-launcher-tests/LauncherChecks.csproj') -c Release "--property:BaseOutputPath=$checksOutput" -- --verify-native-preview $publishedNativePreview
        if ($LASTEXITCODE) { throw 'Published NativePreview failed the launcher contract verification after staging' }
    }
    if ($WindowsSignTool) {
        Assert-AllBinariesSigned -Root $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
    }
    $arguments = @('/Qp', ('/O' + $OutputDirectory), ('/DPublishDirectory=' + $PublishDirectory),
        ('/DMyAppVersion=' + $InstallerVersion), ('/DInstallerAppId={{' + $id + '}'), (Join-Path $PSScriptRoot 'installer.iss'))
    if ($PreparationBundle) { $arguments = @('/DSourcePreparationIncluded=1') + $arguments }
    if ($NativePreviewDirectory) { $arguments = @('/DNativePreviewIncluded=1') + $arguments }
    if ($NativePreviewUpgradeOnly) { $arguments = @('/DNativePreviewUpgradeOnly=1') + $arguments }
    if ($IncludeModStudio) {
        $arguments = @('/DIncludeModStudio=1', ('/DModToolsWheelInclude=' + $wheelInclude),
            ('/DModToolsMech3axInclude=' + $mech3axInclude)) + $arguments
    }
    if ($WindowsSignTool) {
        $signCommand = '$q' + [IO.Path]::GetFullPath($WindowsSignTool) + '$q sign /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 /dlib $q' + [IO.Path]::GetFullPath($SigningDlib) + '$q /dmdf $q' + [IO.Path]::GetFullPath($SigningMetadata) + '$q $f'
        $arguments = @('/DWindowsSigning=1', ('/Sartifact-signing=' + $signCommand)) + $arguments
    }
    & $Compiler @arguments
    if ($LASTEXITCODE) { throw 'Inno Setup compilation failed' }
    if ($wheelInventory) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventory }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
    if ($mech3axStaged) {
        Assert-StagedMech3Ax -BundledPython $bundledPython -PackageScript $mech3axPackage `
            -StageFolder $mech3axStage
    }
    $setupFilename = "corecriticalinstaller-$InstallerVersion.exe"
    $setup = Join-Path $OutputDirectory $setupFilename
    if (!(Test-Path -LiteralPath $setup -PathType Leaf)) { throw 'Compiler did not produce the expected installer' }
    if ($WindowsSignTool) {
        & $WindowsSignTool verify /pa /all /v $setup
        $setupSignature = Get-AuthenticodeSignature -LiteralPath $setup
        if ($LASTEXITCODE -or $setupSignature.Status -ne 'Valid' -or -not [bool]$setupSignature.TimeStamperCertificate) {
            throw 'Final installer signature verification failed'
        }
    }
    $publishedPreviewManifest = $(if ($NativePreviewDirectory) {
            [System.IO.File]::ReadAllText((Join-Path $PublishDirectory 'NativePreview/runtime.json')) | ConvertFrom-Json
        } else { $null })
    $receipt = [ordered]@{
        kind                         = $(if ($NativePreviewUpgradeOnly) { 'mw3-re-in-place-update' } elseif ($NativePreviewDirectory) { 'mw3-re-playtest-preview' } elseif ($PreparationBundle) { 'private-source-preparation-playtest-preview' } else { 'local-launcher-preview-not-playable-release' })
        version                      = $InstallerVersion
        setup_filename               = $setupFilename
        compiler_sha256              = (Get-FileHash -LiteralPath $Compiler).Hash.ToLowerInvariant()
        setup_sha256                 = (Get-FileHash -LiteralPath $setup).Hash.ToLowerInvariant()
        setup_bytes                  = (Get-Item -LiteralPath $setup).Length
        source_preparation_included  = [bool]$PreparationBundle
        native_preview_included      = [bool]$NativePreviewDirectory
        native_preview_upgrade_only  = [bool]$NativePreviewUpgradeOnly
        native_preview_source_commit = $(if ($publishedPreviewManifest) { [string]$publishedPreviewManifest.provenance.source_commit } else { $null })
        windows_signed               = [bool]$WindowsSignTool
        clean_windows_verified       = $false
        mod_studio_included          = [bool]$IncludeModStudio
        mod_tools_included           = [bool]$modToolsStaged
    }
    Assert-InstallerStudioReceipt -Receipt ([pscustomobject]$receipt) -IncludeModStudio ([bool]$IncludeModStudio)
    $receipt | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'installer-build.json')
    Write-Output "Launcher preview installer: $setup"
}
