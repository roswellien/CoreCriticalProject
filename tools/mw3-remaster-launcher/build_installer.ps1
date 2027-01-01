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
    [string]$NumPyWheel = ''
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

function Get-PinnedWheels {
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

    # Every bundled wheel comes from exactly one pinned requirement line. The
    # installer bundles only the cp314 win_amd64 wheel of each package, the same
    # platform tag the bundled Python interpreter carries.
    $pins = New-Object 'System.Collections.Generic.List[object]'
    foreach ($line in $logicalLines) {
        if (-not ($line -match '^([A-Za-z0-9][A-Za-z0-9._-]*)==([0-9]+(?:\.[0-9]+)+)\b')) {
            continue
        }
        $name = $Matches[1]
        $version = $Matches[2]
        $hashes = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
        foreach ($match in [regex]::Matches($line, '--hash=sha256:([0-9a-fA-F]{64})\b')) {
            $null = $hashes.Add($match.Groups[1].Value.ToLowerInvariant())
        }
        if ($hashes.Count -eq 0) {
            throw "No SHA-256 hashes found for $name $version in $RequirementsPath"
        }
        # Pillow imports as PIL; every other pinned package imports under its
        # own lowercased name.
        $moduleName = $name.ToLowerInvariant()
        if ($name -ieq 'Pillow') { $moduleName = 'PIL' }
        $pins.Add([pscustomobject]@{
            Name       = $name
            Version    = $version
            ModuleName = $moduleName
            WheelName  = "$($name.ToLowerInvariant())-$version-cp314-cp314-win_amd64.whl"
            Hashes     = $hashes
        })
    }
    $pillowPins = @($pins | Where-Object { $_.Name -ieq 'Pillow' })
    $numpyPins = @($pins | Where-Object { $_.Name -ieq 'NumPy' })
    if ($pins.Count -ne 2 -or $pillowPins.Count -ne 1 -or $numpyPins.Count -ne 1) {
        throw "Expected exactly one Pillow== and one NumPy== requirement in $RequirementsPath"
    }
    return $pins.ToArray()
}

function Resolve-PinnedWheel {
    param(
        [Parameter(Mandatory = $true)]$Pin,
        [Parameter(Mandatory = $true)][string]$DownloadDirectory,
        [string]$WheelPath = ''
    )

    if ($WheelPath) {
        $resolvedWheel = [IO.Path]::GetFullPath($WheelPath)
        if (-not (Test-Path -LiteralPath $resolvedWheel -PathType Leaf)) {
            throw "Supplied $($Pin.Name) wheel does not exist: $resolvedWheel"
        }
        Assert-UnlinkedPath -Path $resolvedWheel -IncludeParents
        $actualFileName = [IO.Path]::GetFileName($resolvedWheel)
        if ($actualFileName -ine $Pin.WheelName) {
            throw "Expected $($Pin.Name) wheel $($Pin.WheelName), got: $actualFileName"
        }
        $actualHash = (
            Get-FileHash -LiteralPath $resolvedWheel -Algorithm SHA256
        ).Hash.ToLowerInvariant()
        if (-not $Pin.Hashes.Contains($actualHash)) {
            throw "Supplied $($Pin.Name) wheel differs from its pinned SHA-256: $resolvedWheel"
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

    $metadataUrl = "https://pypi.org/pypi/$($Pin.Name.ToLowerInvariant())/$($Pin.Version)/json"
    $metadata = Invoke-RestMethod -Uri $metadataUrl
    $wheelEntries = @($metadata.urls | Where-Object {
            $_.packagetype -eq 'bdist_wheel' -and $_.filename -ceq $Pin.WheelName
        })
    if ($wheelEntries.Count -ne 1) {
        throw "PyPI metadata for $($Pin.Name) $($Pin.Version) did not list a unique $($Pin.WheelName)"
    }
    $wheelUrl = [string]$wheelEntries[0].url
    $expectedHost = 'https://files.pythonhosted.org/'
    if (-not $wheelUrl.StartsWith($expectedHost, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Unexpected $($Pin.Name) wheel download URL: $wheelUrl"
    }
    $expectedHash = ([string]$wheelEntries[0].digests.sha256).ToLowerInvariant()
    if (-not $Pin.Hashes.Contains($expectedHash)) {
        throw "PyPI SHA-256 for $($Pin.WheelName) is not pinned in tools/release/mod-tools-requirements.txt"
    }

    $downloadedWheel = Join-Path $DownloadDirectory $Pin.WheelName
    Invoke-WebRequest -Uri $wheelUrl -OutFile $downloadedWheel
    $actualHash = (
        Get-FileHash -LiteralPath $downloadedWheel -Algorithm SHA256
    ).Hash.ToLowerInvariant()
    if ($actualHash -cne $expectedHash) {
        throw "Downloaded $($Pin.WheelName) differs from its pinned SHA-256"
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
        $Inventory,
        # Several pinned wheels extract into one shared site-packages root: the
        # first creates it, later ones reuse it without overwriting any member.
        [switch]$AllowExistingRoot,
        [object[]]$RootInventories = @()
    )
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    if ($null -eq $Inventory) {
        $hash = (Get-FileHash -LiteralPath $WheelPath -Algorithm SHA256).Hash.ToLowerInvariant()
        $Inventory = Get-WheelInventory -WheelPath $WheelPath -ExpectedSha256 $hash
    }
    $destFull = [IO.Path]::GetFullPath($Destination)
    Assert-UnlinkedPath -Path $destFull -IncludeParents
    if (Test-Path -LiteralPath $destFull) {
        if (-not $AllowExistingRoot) { throw "Wheel extraction target already exists: $destFull" }
        if (-not (Test-Path -LiteralPath $destFull -PathType Container)) {
            throw "Wheel extraction target is not a directory: $destFull"
        }
    } else {
        [IO.Directory]::CreateDirectory($destFull) | Out-Null
    }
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
    # The whole root must equal the union of every wheel extracted so far.
    if ($RootInventories.Count -eq 0) { $RootInventories = @($Inventory) }
    else { $RootInventories = @($RootInventories) + @($Inventory) }
    Assert-WheelInventory -Root $destFull -Inventory $RootInventories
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
    # Return every shipped Mod Tools relative path so wheel staging can refuse
    # any wheel member that would collide with the shipped source inventory.
    return @($seenFiles)
}

function Write-ModToolsVersionManifest {
    param(
        [Parameter(Mandatory = $true)][string]$ModToolsRoot,
        [Parameter(Mandatory = $true)][string]$ToolsVersion,
        [Parameter(Mandatory = $true)][string]$MinModStudioVersion,
        # One entry per staged pinned wheel: @{ Pin = ...; Wheel = @{ Sha256 = ... } }.
        [Parameter(Mandatory = $true)][object[]]$Wheels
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
    }
    foreach ($staged in $Wheels) {
        $key = $staged.Pin.Name.ToLowerInvariant()
        $versionManifest["${key}_version"] = $staged.Pin.Version
        $versionManifest["${key}_wheel_sha256"] = $staged.Wheel.Sha256
    }
    $versionManifest['files'] = $files
    $manifestJson = ($versionManifest | ConvertTo-Json -Depth 5) + "`n"
    $manifestPath = Join-Path $ModToolsRoot 'tools-version.json'
    [IO.File]::WriteAllText($manifestPath, $manifestJson, [Text.UTF8Encoding]::new($false))
}

function Stage-ModToolsWheels {
    param(
        [Parameter(Mandatory = $true)][object[]]$Pins,
        # Lowercased package name -> caller-supplied wheel path ('' to download).
        [Parameter(Mandatory = $true)][hashtable]$SuppliedWheelPaths,
        [Parameter(Mandatory = $true)][string]$DownloadDirectory,
        [Parameter(Mandatory = $true)][string]$SitePackagesRoot,
        # Relative paths already claimed by the shipped Mod Tools source inventory.
        [Parameter(Mandatory = $true)][System.Collections.Generic.HashSet[string]]$ClaimedPaths,
        # Filled with 'Tools/ModTools/site-packages/<member>' -> SHA-256 per wheel PE.
        [Parameter(Mandatory = $true)][System.Collections.Generic.Dictionary[string,string]]$VerifiedPeHashes
    )

    $staged = New-Object 'System.Collections.Generic.List[object]'
    foreach ($pin in $Pins) {
        $key = $pin.Name.ToLowerInvariant()
        $wheelPath = ''
        if ($SuppliedWheelPaths.ContainsKey($key)) {
            $wheelPath = [string]$SuppliedWheelPaths[$key]
        }
        $wheelInfo = Resolve-PinnedWheel -Pin $pin -DownloadDirectory $DownloadDirectory -WheelPath $wheelPath
        $inventory = Get-WheelInventory -WheelPath $wheelInfo.Path -ExpectedSha256 $wheelInfo.Sha256
        # The wheel's own LICENSE files must ship inside the bundle.
        Assert-WheelLicenseFiles -Inventory $inventory -PackageName $pin.Name -Version $pin.Version | Out-Null
        # Refuse duplicate paths across wheels and against the shipped source inventory.
        foreach ($member in @($inventory.Files.Keys)) {
            # Claimed paths start at the Mod Tools root, one level above the wheel's own paths.
            if (-not $ClaimedPaths.Add('site-packages/' + $member)) {
                throw "Wheel member collides with another pinned wheel or the shipped Mod Tools files: $member"
            }
        }
        if ($staged.Count -eq 0) {
            Expand-WheelArchive -WheelPath $wheelInfo.Path -Destination $SitePackagesRoot -Inventory $inventory
        } else {
            Expand-WheelArchive -WheelPath $wheelInfo.Path -Destination $SitePackagesRoot -Inventory $inventory `
                -AllowExistingRoot -RootInventories @($staged | ForEach-Object { $_.Inventory })
        }
        $staged.Add([pscustomobject]@{ Pin = $pin; Wheel = $wheelInfo; Inventory = $inventory })
        Assert-WheelInventory -Root $SitePackagesRoot -Inventory @($staged | ForEach-Object { $_.Inventory })
        foreach ($relative in @($inventory.PeFiles.Keys)) {
            $null = $VerifiedPeHashes.Add('Tools/ModTools/site-packages/' + $relative, $inventory.PeFiles[$relative])
        }
    }
    return $staged.ToArray()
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
    if (($PillowWheel -or $NumPyWheel) -and !$IncludeModStudio) { throw 'Supply -IncludeModStudio when providing -PillowWheel or -NumPyWheel' }
    if (!(Test-Path -LiteralPath $Compiler -PathType Leaf)) { throw 'Select an installed Inno Setup ISCC.exe compiler. No compiler is downloaded or installed by this build.' }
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
    $wheelInventories = [Collections.Generic.List[object]]::new()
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
        $modToolsFiles = @(Copy-ModToolsFiles `
            -RepoRoot $repoRoot `
            -ManifestPath $manifestPath `
            -Destination $modToolsRoot)

        # One loop over every pinned wheel (Pillow, NumPy): resolve each against
        # its pinned SHA-256, check its inventory and bundled LICENSE files, reject
        # collisions with the shipped source inventory and across wheels, extract
        # all of them into one shared site-packages root, and pin every PE member.
        $pins = Get-PinnedWheels -RequirementsPath $requirementsPath
        $suppliedWheelPaths = @{}
        foreach ($pin in $pins) {
            $supplied = ''
            if ($pin.Name -ieq 'Pillow') { $supplied = $PillowWheel }
            if ($pin.Name -ieq 'NumPy') { $supplied = $NumPyWheel }
            $suppliedWheelPaths[$pin.Name.ToLowerInvariant()] = $supplied
        }
        $sitePackagesRoot = [IO.Path]::GetFullPath((Join-Path $modToolsRoot 'site-packages'))
        $claimedPaths = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        foreach ($modToolsFile in $modToolsFiles) { $null = $claimedPaths.Add($modToolsFile) }
        $stagedWheels = @(Stage-ModToolsWheels `
            -Pins $pins `
            -SuppliedWheelPaths $suppliedWheelPaths `
            -DownloadDirectory $OutputDirectory `
            -SitePackagesRoot $sitePackagesRoot `
            -ClaimedPaths $claimedPaths `
            -VerifiedPeHashes $verifiedPeHashes)
        foreach ($staged in $stagedWheels) { $wheelInventories.Add($staged.Inventory) }
        $wheelInclude = Join-Path $OutputDirectory 'mod-tools-wheel.iss'
        Write-WheelInnoInclude -PublishDirectory $PublishDirectory -Inventory $wheelInventories.ToArray() -IncludePath $wheelInclude

        Write-ModToolsVersionManifest `
            -ModToolsRoot $modToolsRoot `
            -ToolsVersion $InstallerVersion `
            -MinModStudioVersion $modStudioVersion `
            -Wheels $stagedWheels

        # Pass -B so the smoke test does not leave __pycache__ files inside Tools/ModTools.
        $bridgeScript = Join-Path $modToolsRoot 'games/mw3/mod-tools/studio_bridge.py'
        $bridgeLines = & $bundledPython -I -B $bridgeScript version
        if ($LASTEXITCODE) {
            throw "Bundled studio_bridge.py version check failed (exit $LASTEXITCODE)"
        }
        $bridgeText = ($bridgeLines -join "`n").Trim()
        $bridgeInfo = $bridgeText | ConvertFrom-Json
        if (-not $bridgeInfo.ok) {
            throw "Bundled studio_bridge.py did not report ok: $bridgeText"
        }
        foreach ($staged in $stagedWheels) {
            $field = $staged.Pin.Name.ToLowerInvariant()
            if ([string]$bridgeInfo.$field -cne $staged.Pin.Version) {
                throw "Bundled studio_bridge.py did not report pinned $($staged.Pin.Name) $($staged.Pin.Version): $bridgeText"
            }
        }
        # Synthetic array/image smoke test against the installed bundle alone:
        # no checkout, PYTHONPATH or current-directory dependency (python -I -B).
        $smokeLines = New-Object 'System.Collections.Generic.List[string]'
        $null = $smokeLines.Add('import ' + (($stagedWheels | ForEach-Object { $_.Pin.ModuleName }) -join ', '))
        $null = $smokeLines.Add('from PIL import Image')
        $null = $smokeLines.Add('array = numpy.arange(6, dtype=numpy.float32).reshape(2, 3)')
        $null = $smokeLines.Add('assert array.sum() == 15.0 and array[1, 2] == 5.0')
        $null = $smokeLines.Add("assert Image.new('RGB', (2, 2)).getpixel((0, 0)) == (0, 0, 0)")
        foreach ($staged in $stagedWheels) {
            $null = $smokeLines.Add("assert $($staged.Pin.ModuleName).__version__ == '$($staged.Pin.Version)'")
        }
        & $bundledPython -I -B -c ($smokeLines -join '; ')
        if ($LASTEXITCODE) {
            throw "Bundled Pillow/NumPy array/image smoke test failed (exit $LASTEXITCODE)"
        }
        $modToolsStaged = $true
    }
    if ($wheelInventories.Count -gt 0) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventories.ToArray() }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
    if ($WindowsSignTool -or $SigningDlib -or $SigningMetadata) {
        Invoke-ApplicationSigning -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes `
            -WheelInventory $wheelInventories.ToArray() -SitePackagesRoot $sitePackagesRoot `
            -SignScript (Join-Path $PSScriptRoot 'sign_windows.ps1') `
            -WindowsSignTool $WindowsSignTool -SigningDlib $SigningDlib -SigningMetadata $SigningMetadata `
            -ReceiptPath (Join-Path $OutputDirectory 'application-signatures.json')
    }
    if ($wheelInventories.Count -gt 0) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventories.ToArray() }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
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
    if ($IncludeModStudio) { $arguments = @('/DIncludeModStudio=1', ('/DModToolsWheelInclude=' + $wheelInclude)) + $arguments }
    if ($WindowsSignTool) {
        $signCommand = '$q' + [IO.Path]::GetFullPath($WindowsSignTool) + '$q sign /fd SHA256 /tr http://timestamp.acs.microsoft.com /td SHA256 /dlib $q' + [IO.Path]::GetFullPath($SigningDlib) + '$q /dmdf $q' + [IO.Path]::GetFullPath($SigningMetadata) + '$q $f'
        $arguments = @('/DWindowsSigning=1', ('/Sartifact-signing=' + $signCommand)) + $arguments
    }
    & $Compiler @arguments
    if ($LASTEXITCODE) { throw 'Inno Setup compilation failed' }
    if ($wheelInventories.Count -gt 0) { Assert-WheelInventory -Root $sitePackagesRoot -Inventory $wheelInventories.ToArray() }
    Assert-ModToolsPeFiles -PublishDirectory $PublishDirectory -VerifiedPeHashes $verifiedPeHashes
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
