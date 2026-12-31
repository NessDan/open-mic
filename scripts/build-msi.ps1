[CmdletBinding()]
param(
    [Parameter()]
    [ValidatePattern('^\d+\.\d+\.\d+$')]
    [string]$Version = "1.1.0",

    [Parameter()]
    [switch]$Rebuild,

    [Parameter()]
    [switch]$InstallLocal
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

if ($InstallLocal) {
    Write-Host "Upgrading local per-user OpenMic installation silently via msiexec..."
    $wasRunning = @(Get-Process -Name "open-mic" -ErrorAction SilentlyContinue).Count -gt 0
    $studioVisible = $false
    if ($wasRunning) {
        Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class OpenMicWinProbe {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr FindWindowW(string lpClassName, string lpWindowName);
    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);
}
"@ -ErrorAction SilentlyContinue
        try {
            $studioHwnd = [OpenMicWinProbe]::FindWindowW("OpenMicStudioWindowClass", "OpenMic Studio")
            if ($studioHwnd -ne [IntPtr]::Zero -and [OpenMicWinProbe]::IsWindowVisible($studioHwnd)) {
                $studioVisible = $true
            }
        } catch {}
    }

    # If reinstalling the exact same version locally, remove that same ProductCode first to avoid 1638.
    # Version bumps (e.g. 1.0.0 -> 1.1.0) go straight through MSI MajorUpgrade with zero pre-uninstall.
    $sameVerEntries = @(
        Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\*' -ErrorAction SilentlyContinue |
        Where-Object { $_.DisplayName -eq 'OpenMic' -and $_.DisplayVersion -eq $Version }
    )
    foreach ($entry in $sameVerEntries) {
        $pc = $entry.PSChildName
        if ($pc -match '^\{[0-9A-Fa-f-]+\}$') {
            Write-Host "  Same version ($Version) already installed ($pc); removing before reinstalling..."
            $rmProc = Start-Process -FilePath "msiexec.exe" -ArgumentList @("/x", $pc, "/qn", "/norestart") -Wait -PassThru -NoNewWindow
            if ($rmProc.ExitCode -ne 0 -and $rmProc.ExitCode -ne 1605) {
                throw "Failed removing existing same-version install ${pc} (exit $($rmProc.ExitCode))"
            }
        }
    }

    $MsiLog = Join-Path $BuildDir "msi_install_local.log"
    if (Test-Path -LiteralPath $MsiLog) { Remove-Item -LiteralPath $MsiLog -Force }
    $msiProc = Start-Process -FilePath "msiexec.exe" -ArgumentList @("/i", $MsiPath, "/qn", "/norestart", "/l*v", $MsiLog) -Wait -PassThru -NoNewWindow
    if ($msiProc.ExitCode -ne 0 -and $msiProc.ExitCode -ne 3010) {
        Write-Warning "msiexec exited with code $($msiProc.ExitCode). Tail of ${MsiLog}:"
        if (Test-Path -LiteralPath $MsiLog) { Get-Content -LiteralPath $MsiLog -Tail 40 }
        throw "Local MSI upgrade failed with exit code $($msiProc.ExitCode)"
    }

    $InstalledExe = Join-Path $env:LOCALAPPDATA "Programs\OpenMic\open-mic.exe"
    if (-not (Test-Path -LiteralPath $InstalledExe)) {
        throw "Expected installed binary missing after MSI upgrade: $InstalledExe"
    }

    $verOut = (& $InstalledExe --version | Out-String).Trim()
    if ($verOut -ne "OpenMic $Version") {
        throw "Installed binary version mismatch: expected 'OpenMic $Version', got '$verOut'"
    }

    $selfOut = (& $InstalledExe --self-test | Out-String)
    if ($LASTEXITCODE -ne 0) {
        Write-Warning $selfOut
        throw "Installed open-mic.exe --self-test failed with exit code $LASTEXITCODE"
    }

    $instCount = @(
        Get-ChildItem 'HKCU:\Software\Microsoft\Installer\Products' -ErrorAction SilentlyContinue |
        ForEach-Object { Get-ItemProperty $_.PSPath } |
        Where-Object { $_.ProductName -eq 'OpenMic' }
    ).Count
    Write-Host ("  Installed OK -> {0} ({1}, self-test PASS, HKCU MSI entries: {2})" -f $InstalledExe, $verOut, $instCount)
    if ($instCount -ne 1) {
        throw "Expected exactly 1 OpenMic entry in HKCU Installer Products after upgrade, found $instCount"
    }

    if ($wasRunning) {
        if ($studioVisible) {
            Write-Host "  Relaunching OpenMic Studio..."
            Start-Process -FilePath $InstalledExe
        } else {
            Write-Host "  Restarting OpenMic silently in tray (--minimized)..."
            Start-Process -FilePath $InstalledExe -ArgumentList @("--minimized")
        }
    }
}
