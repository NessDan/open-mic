[CmdletBinding()]
param(
    [Parameter()]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string]$Version = "1.0.0",

    [Parameter()]
    [switch]$Rebuild
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$BuildDir = Join-Path $RepoRoot "build"
$ReleaseDir = Join-Path $BuildDir "Release"
$DistDir = Join-Path $RepoRoot "dist"

$ExePath = Join-Path $ReleaseDir "open-mic.exe"
$CaDllPath = Join-Path $ReleaseDir "openmic_msi_ca.dll"
$BuilderPath = Join-Path $ReleaseDir "openmic_make_msi.exe"
$LicensePath = Join-Path $RepoRoot "LICENSE"
$ReadmePath = Join-Path $RepoRoot "README.md"
$IconPath = Join-Path $RepoRoot "resources\openmic.ico"
$MsiPath = Join-Path $DistDir "OpenMic-$Version-win-x64.msi"
$LegacyZipPath = Join-Path $DistDir "OpenMic-$Version-win-x64.zip"

$needBuild = $Rebuild -or (-not (Test-Path -LiteralPath $ExePath)) -or
             (-not (Test-Path -LiteralPath $CaDllPath)) -or
             (-not (Test-Path -LiteralPath $BuilderPath))

if ($needBuild) {
    if (-not (Test-Path -LiteralPath (Join-Path $BuildDir "CMakeCache.txt"))) {
        & cmake -B $BuildDir -G "Visual Studio 17 2022" -A x64
        if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
    }
    & cmake --build $BuildDir --config Release --target open-mic openmic_msi_ca openmic_make_msi
    if ($LASTEXITCODE -ne 0) { throw "CMake Release build failed." }
}

foreach ($f in @($ExePath, $CaDllPath, $BuilderPath, $LicensePath, $ReadmePath, $IconPath)) {
    if (-not (Test-Path -LiteralPath $f)) {
        throw "Required file missing: $f"
    }
}

if (-not (Test-Path -LiteralPath $DistDir)) {
    New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
}

& $BuilderPath `
    --out $MsiPath `
    --version $Version `
    --exe $ExePath `
    --license $LicensePath `
    --readme $ReadmePath `
    --icon $IconPath `
    --ca-dll $CaDllPath
if ($LASTEXITCODE -ne 0) {
    throw "openmic_make_msi failed with exit code $LASTEXITCODE."
}

if (Test-Path -LiteralPath $LegacyZipPath) {
    Remove-Item -LiteralPath $LegacyZipPath -Force
}

$msiSizeKb = [Math]::Round((Get-Item -LiteralPath $MsiPath).Length / 1KB, 1)
$sha256 = (Get-FileHash -LiteralPath $MsiPath -Algorithm SHA256).Hash.ToUpperInvariant()
Write-Host ("MSI Size: {0} KB" -f $msiSizeKb)
Write-Host ("SHA-256:  {0}" -f $sha256)
