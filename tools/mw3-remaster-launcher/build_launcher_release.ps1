param(
    [Parameter(Mandatory=$true)][string]$Compiler,
    [Parameter(Mandatory=$true)][string]$PublishDirectory,
    [Parameter(Mandatory=$true)][string]$NativePreviewDirectory,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [Parameter(Mandatory=$true)][string]$Version,
    [Parameter(Mandatory=$true)][long]$Sequence,
    [Parameter(Mandatory=$true)][string]$SigningKey,
    [Parameter(Mandatory=$true)][string]$KeyId,
    [Parameter(Mandatory=$true)][string]$WindowsSignTool,
    [Parameter(Mandatory=$true)][string]$SigningDlib,
    [Parameter(Mandatory=$true)][string]$SigningMetadata,
    [switch]$IncludeModStudio = $true,
    [string]$PlannerPythonArchive = '',
    [string]$PillowWheel = '',
    [string]$NumPyWheel = ''
)
# One release produces a full installer plus the separate launcher-only update.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'native_preview_helpers.ps1')
if (($PillowWheel -or $NumPyWheel) -and -not $IncludeModStudio) { throw 'Supply -IncludeModStudio when providing -PillowWheel or -NumPyWheel' }
foreach ($inputDirectory in @($PublishDirectory, $NativePreviewDirectory)) {
    if (-not (Test-Path -LiteralPath $inputDirectory -PathType Container)) { throw "Missing release input directory: $inputDirectory" }
    Assert-UnlinkedPath -Path $inputDirectory -IncludeParents
}
foreach ($inputFile in @($Compiler, $SigningKey, $WindowsSignTool, $SigningDlib, $SigningMetadata, $PlannerPythonArchive, $PillowWheel, $NumPyWheel)) {
    if (-not $inputFile) { continue }
    if (-not (Test-Path -LiteralPath $inputFile -PathType Leaf)) { throw "Missing release input file: $inputFile" }
    Assert-UnlinkedPath -Path $inputFile -IncludeParents
}
$suppliedWheels = @()
if ($PillowWheel) { $suppliedWheels += [pscustomobject]@{ Name = 'Pillow'; Path = $PillowWheel } }
if ($NumPyWheel) { $suppliedWheels += [pscustomobject]@{ Name = 'NumPy'; Path = $NumPyWheel } }
if ($suppliedWheels.Count -gt 0) {
    # Validate the supplied requirements pins before any native signing side effects.
    & {
        param($installerScript, $wheels, $requirementsInput)
        . $installerScript
        $pins = Get-PinnedWheels -RequirementsPath $requirementsInput
        foreach ($wheel in $wheels) {
            $pin = @($pins | Where-Object { $_.Name -ieq $wheel.Name })[0]
            if ($null -eq $pin) { throw "No pinned requirement for $($wheel.Name) in $requirementsInput" }
            $null = Resolve-PinnedWheel -Pin $pin -DownloadDirectory $pwd -WheelPath $wheel.Path
        }
    } (Join-Path $PSScriptRoot 'build_installer.ps1') $suppliedWheels (Join-Path $PSScriptRoot '../release/mod-tools-requirements.txt')
}
if ($PlannerPythonArchive) {
    $pythonHash = (Get-FileHash -LiteralPath $PlannerPythonArchive -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($pythonHash -cne '90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159') {
        throw 'Bundled planner Python archive differs from its published SHA-256'
    }
}

function Assert-ReleaseInstallerReceipt {
    param([string]$Directory, [bool]$NativeIncluded)
    $receipt = Get-Content -LiteralPath (Join-Path $Directory 'installer-build.json') -Raw | ConvertFrom-Json
    Assert-InstallerStudioReceipt -Receipt $receipt -IncludeModStudio ([bool]$IncludeModStudio)
    $setup = Join-Path $Directory "corecriticalinstaller-$Version.exe"
    $hash = (Get-FileHash -LiteralPath $setup -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($receipt.windows_signed -isnot [bool] -or -not $receipt.windows_signed -or
        $receipt.native_preview_included -isnot [bool] -or $receipt.native_preview_included -ne $NativeIncluded -or
        $receipt.native_preview_upgrade_only -isnot [bool] -or $receipt.native_preview_upgrade_only -or
        $receipt.source_preparation_included -isnot [bool] -or $receipt.source_preparation_included -or
        $receipt.version -cne $Version -or $receipt.setup_sha256 -cne $hash -or
        $receipt.setup_filename -cne [IO.Path]::GetFileName($setup) -or
        $receipt.setup_bytes -ne (Get-Item -LiteralPath $setup).Length) {
        throw 'Release installer receipt does not match the requested signed publication'
    }
    return $receipt
}
$PublishDirectory = [IO.Path]::GetFullPath($PublishDirectory)
$NativePreviewDirectory = [IO.Path]::GetFullPath($NativePreviewDirectory)
$OutputDirectory = [IO.Path]::GetFullPath($OutputDirectory)
$SigningKey = [IO.Path]::GetFullPath($SigningKey)
$numericVersion = ($Version -split '-')[0]
if ([version]::Parse($numericVersion).Build -lt 0 -or $Sequence -lt 1) { throw 'Supply a release version and positive launcher sequence' }
if (Test-Path -LiteralPath $OutputDirectory) { throw 'Use a fresh release output directory' }
foreach ($root in @($PublishDirectory, $NativePreviewDirectory, $OutputDirectory)) {
    if ($SigningKey.StartsWith($root.TrimEnd('\','/') + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'The update private key must stay outside all publication inputs and outputs'
    }
}
if (Test-Path -LiteralPath (Join-Path $PublishDirectory 'Runtime')) {
    throw 'Old precompiled Runtime must never be packaged'
}
# Reject a mismatched update key before signing/building either installer.
$trust = Get-Content -LiteralPath (Join-Path $PublishDirectory 'update-trust.json') -Raw | ConvertFrom-Json
$publicKey = $trust.public_keys.PSObject.Properties[$KeyId]
if (!$publicKey) { throw 'The release update key is not trusted by this launcher publication' }
$privateRsa = [Security.Cryptography.RSA]::Create()
$publicRsa = [Security.Cryptography.RSA]::Create()
try {
    $privateRsa.ImportFromPem([IO.File]::ReadAllText($SigningKey))
    $publicRsa.ImportFromPem([string]$publicKey.Value)
    if ($privateRsa.KeySize -lt 3072 -or
        [Convert]::ToBase64String($privateRsa.ExportSubjectPublicKeyInfo()) -ne [Convert]::ToBase64String($publicRsa.ExportSubjectPublicKeyInfo())) {
        throw 'The update signing key does not match the published launcher trust'
    }
} finally { $privateRsa.Dispose(); $publicRsa.Dispose() }

New-Item -ItemType Directory -Path $OutputDirectory | Out-Null
$checksOutput = (Join-Path $OutputDirectory 'checks-bin') + '/'
$signedNativePreview = Join-Path $OutputDirectory 'NativePreviewSigned'
$global:LASTEXITCODE = 0
& (Join-Path $PSScriptRoot 'sign_native_preview.ps1') -RuntimeDirectory $NativePreviewDirectory -OutputDirectory $signedNativePreview -WindowsSignTool $WindowsSignTool -SigningDlib $SigningDlib -SigningMetadata $SigningMetadata -ReceiptPath (Join-Path $OutputDirectory 'native-preview-signatures.json') -ChecksOutputDirectory $checksOutput
if ($LASTEXITCODE) { throw 'MW3-RE native runtime signing failed' }
$common = @{
    Compiler=$Compiler; PublishDirectory=$PublishDirectory; InstallerVersion=$Version
    WindowsSignTool=$WindowsSignTool; SigningDlib=$SigningDlib; SigningMetadata=$SigningMetadata
    IncludeModStudio=$IncludeModStudio; PlannerPythonArchive=$PlannerPythonArchive; PillowWheel=$PillowWheel; NumPyWheel=$NumPyWheel
}
$launcherSetup = Join-Path $OutputDirectory 'LauncherSetup'
$setupFilename = "corecriticalinstaller-$Version.exe"
$launcherPublish = Join-Path $OutputDirectory 'LauncherPublish'
Copy-Item -LiteralPath $PublishDirectory -Destination $launcherPublish -Recurse
$launcherArguments = $common.Clone()
$launcherArguments.PublishDirectory = $launcherPublish
& (Join-Path $PSScriptRoot 'build_installer.ps1') @launcherArguments -OutputDirectory $launcherSetup
$launcherReceipt = Assert-ReleaseInstallerReceipt -Directory $launcherSetup -NativeIncluded $false
Assert-InstallerStudioReceipt -Receipt $launcherReceipt -IncludeModStudio ([bool]$IncludeModStudio)
$updateDirectory = Join-Path $OutputDirectory 'LauncherUpdate'
& (Join-Path $PSScriptRoot 'build_ccupdate.ps1') -Installer (Join-Path $launcherSetup $setupFilename) `
    -InstallerReceipt (Join-Path $launcherSetup 'installer-build.json') -Version $numericVersion -Sequence $Sequence `
    -SigningKey $SigningKey -KeyId $KeyId -OutputDirectory $updateDirectory -IncludeModStudio:$IncludeModStudio
$fullSetup = Join-Path $OutputDirectory 'Setup'
$fullArguments = @{ OutputDirectory=$fullSetup; NativePreviewDirectory=$signedNativePreview }
& (Join-Path $PSScriptRoot 'build_installer.ps1') @common @fullArguments
$fullReceipt = Assert-ReleaseInstallerReceipt -Directory $fullSetup -NativeIncluded $true
Assert-InstallerStudioReceipt -Receipt $fullReceipt -IncludeModStudio ([bool]$IncludeModStudio)

$artifacts = @{}
foreach ($relative in @("Setup/$setupFilename", "LauncherUpdate/$numericVersion.ccupdate", "LauncherUpdate/$numericVersion.zip")) {
    $path = Join-Path $OutputDirectory $relative
    $artifacts[$relative] = @{ download_filename=[IO.Path]::GetFileName($relative); bytes=(Get-Item -LiteralPath $path).Length; sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
}
$releaseReceipt = @{ version=$Version; installer_download_filename=$setupFilename; launcher_sequence=$Sequence; artifacts=$artifacts; published=$false
    mod_studio_included=[bool]$IncludeModStudio; mod_tools_included=[bool]$IncludeModStudio }
[IO.File]::WriteAllText((Join-Path $OutputDirectory 'launcher-release.json'),
    ($releaseReceipt | ConvertTo-Json -Depth 5), [Text.UTF8Encoding]::new($false))
Write-Output "Release built: Setup/$setupFilename and the matching LauncherUpdate .ccupdate + ZIP. Publish the installer using its exact versioned filename: $setupFilename. Validate the upgrade before publication."
