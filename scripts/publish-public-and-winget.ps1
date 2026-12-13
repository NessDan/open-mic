[CmdletBinding()]
param(
    [Parameter()]
    [ValidatePattern('^\d+\.\d+\.\d+([\-+][0-9A-Za-z\.-]+)?$')]
    [string]$Version = "1.0.0"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RepoOwner = "NessDan"
$RepoName = "open-mic"
$FullRepo = "$RepoOwner/$RepoName"
$UpstreamWingetRepo = "microsoft/winget-pkgs"
$ForkWingetRepo = "$RepoOwner/winget-pkgs"

$RepoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$DistDir = Join-Path $RepoRoot "dist"
$ZipName = "OpenMic-$Version-win-x64.zip"
$ZipPath = Join-Path $DistDir $ZipName
$ManifestDir = Join-Path $RepoRoot "winget\manifests\n\NessDan\OpenMic\$Version"
$InstallerManifestPath = Join-Path $ManifestDir "NessDan.OpenMic.installer.yaml"
$Tag = "v$Version"

function Write-Step {
    param([string]$Message)
    Write-Host ""
    Write-Host "==> $Message" -ForegroundColor Cyan
}

function Invoke-External {
    param(
        [Parameter(Mandatory)]
        [string]$FilePath,
        [Parameter()]
        [string[]]$ArgumentList = @()
    )

    $prevEap = $ErrorActionPreference
    $hasNativePref = $null -ne (Get-Variable -Name PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue)
    $prevNativePref = $false
    if ($hasNativePref) {
        $prevNativePref = $PSNativeCommandUseErrorActionPreference
        $PSNativeCommandUseErrorActionPreference = $false
    }

    try {
        $ErrorActionPreference = "Continue"
        $output = & $FilePath @ArgumentList 2>&1
        $exitCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $prevEap
        if ($hasNativePref) {
            $PSNativeCommandUseErrorActionPreference = $prevNativePref
        }
    }

    $lines = @()
    if ($null -ne $output) {
        $lines = @($output | Where-Object { $null -ne $_ } | ForEach-Object { $_.ToString() })
    }

    return [pscustomobject]@{
        ExitCode = $exitCode
        Output   = ($lines -join [Environment]::NewLine).Trim()
    }
}

function Invoke-GhRequired {
    param(
        [Parameter(Mandatory)]
        [string[]]$ArgumentList,
        [Parameter()]
        [string]$FailureContext = "GitHub CLI command failed"
    )

    $result = Invoke-External -FilePath "gh" -ArgumentList $ArgumentList
    if ($result.ExitCode -ne 0) {
        throw "$FailureContext (exit $($result.ExitCode)): $($result.Output)"
    }
    return $result.Output
}

function New-TempUtf8File {
    param([string]$Content)
    $tmpPath = [System.IO.Path]::GetTempFileName()
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($tmpPath, $Content, $utf8NoBom)
    return $tmpPath
}

function Invoke-GhApiJson {
    param(
        [Parameter(Mandatory)]
        [string]$Endpoint,
        [Parameter(Mandatory)]
        [string]$Method,
        [Parameter(Mandatory)]
        [object]$Body,
        [Parameter()]
        [string]$Jq = ""
    )

    $json = $Body | ConvertTo-Json -Depth 10 -Compress
    $tmpPath = New-TempUtf8File -Content $json
    try {
        $argsList = @("api", $Endpoint, "-X", $Method, "--input", $tmpPath)
        if (-not [string]::IsNullOrWhiteSpace($Jq)) {
            $argsList += @("--jq", $Jq)
        }
        return (Invoke-GhRequired -ArgumentList $argsList -FailureContext "gh api $Method $Endpoint failed").Trim()
    }
    finally {
        Remove-Item -LiteralPath $tmpPath -Force -ErrorAction SilentlyContinue
    }
}

# (a) Verify GitHub CLI authentication
Write-Step "Checking GitHub CLI authentication"
if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    Write-Error "GitHub CLI ('gh') was not found on PATH. Install it via: winget install GitHub.cli"
    exit 1
}

$authCheck = Invoke-External -FilePath "gh" -ArgumentList @("auth", "status")
if ($authCheck.ExitCode -ne 0) {
    Write-Host "GitHub CLI is not signed in." -ForegroundColor Yellow
    Write-Host "Sign in from your normal PowerShell terminal and re-run this script:" -ForegroundColor Yellow
    Write-Host "  gh auth login" -ForegroundColor White
    Write-Host "Or refresh token scopes if already logged in:" -ForegroundColor Yellow
    Write-Host "  gh auth refresh -h github.com -s public_repo" -ForegroundColor White
    exit 1
}
Write-Host "GitHub CLI authenticated." -ForegroundColor Green

# (b) Verify or build release zip
Write-Step "Verifying release archive $ZipName"
if (-not (Test-Path -LiteralPath $ZipPath)) {
    $exePath = Join-Path $RepoRoot "build\Release\open-mic.exe"
    $licensePath = Join-Path $RepoRoot "LICENSE"
    $readmePath = Join-Path $RepoRoot "README.md"

    foreach ($requiredFile in @($exePath, $licensePath, $readmePath)) {
        if (-not (Test-Path -LiteralPath $requiredFile)) {
            Write-Error "Missing required file '$requiredFile'. Build Release first with: cmake --build build --config Release"
            exit 1
        }
    }

    if (-not (Test-Path -LiteralPath $DistDir)) {
        New-Item -ItemType Directory -Path $DistDir -Force | Out-Null
    }

    Write-Host "Building $ZipPath from Release binary, LICENSE, and README.md..."
    Compress-Archive -Path @($exePath, $licensePath, $readmePath) -DestinationPath $ZipPath -Force
}

$zipSizeKb = [Math]::Round((Get-Item -LiteralPath $ZipPath).Length / 1KB, 1)
Write-Host "Archive ready: $ZipPath ($zipSizeKb KB)" -ForegroundColor Green

# (c) Verify SHA-256 against WinGet installer manifest and run winget validate
Write-Step "Verifying SHA-256 and validating WinGet manifest"
if (-not (Test-Path -LiteralPath $InstallerManifestPath)) {
    Write-Error "WinGet installer manifest not found at: $InstallerManifestPath"
    exit 1
}

$zipSha256 = (Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash.ToUpperInvariant()
$installerYaml = Get-Content -LiteralPath $InstallerManifestPath -Raw
$shaMatch = [regex]::Match($installerYaml, '(?m)^\s*InstallerSha256:\s*([0-9A-Fa-f]{64})\s*$')
if (-not $shaMatch.Success) {
    Write-Error "Could not find a 64-hex-character InstallerSha256 in $InstallerManifestPath"
    exit 1
}

$manifestSha256 = $shaMatch.Groups[1].Value.ToUpperInvariant()
if ($manifestSha256 -eq ("0" * 64)) {
    Write-Error "InstallerSha256 in $InstallerManifestPath is still a placeholder (all zeros). Update it to $zipSha256 before publishing."
    exit 1
}
if ($manifestSha256 -ne $zipSha256) {
    Write-Error "SHA-256 mismatch!`n  Archive ($ZipName): $zipSha256`n  Manifest ($InstallerManifestPath): $manifestSha256"
    exit 1
}
Write-Host "SHA-256 verified: $zipSha256" -ForegroundColor Green

if (-not (Get-Command winget -ErrorAction SilentlyContinue)) {
    Write-Error "'winget' was not found on PATH."
    exit 1
}

$validateRes = Invoke-External -FilePath "winget" -ArgumentList @("validate", "--manifest", $ManifestDir, "--disable-interactivity")
if ($validateRes.Output) {
    Write-Host $validateRes.Output
}
if ($validateRes.ExitCode -ne 0) {
    Write-Error "winget validate failed with exit code $($validateRes.ExitCode)."
    exit 1
}

# (d) Make NessDan/open-mic public and set description + topics
Write-Step "Configuring GitHub repository visibility, description, and topics ($FullRepo)"
$currentVisibility = (Invoke-GhRequired -ArgumentList @("repo", "view", $FullRepo, "--json", "visibility", "--jq", ".visibility") -FailureContext "Failed to inspect $FullRepo").Trim().ToUpperInvariant()
if ($currentVisibility -ne "PUBLIC") {
    Write-Host "Switching $FullRepo visibility from $currentVisibility to PUBLIC..."
    Invoke-GhRequired -ArgumentList @("repo", "edit", $FullRepo, "--visibility", "public", "--accept-visibility-change-consequences") -FailureContext "Failed to make $FullRepo public" | Out-Null
} else {
    Write-Host "$FullRepo is already public."
}

$repoDescription = "Ultra-lightweight native Windows C++20 voice-activated Push-to-Talk utility with click-filtering DSP VAD, instant mute toggle, WASAPI audio cues, and corner HUD."
$topics = @(
    "deadlock",
    "push-to-talk",
    "voice-activity-detection",
    "wasapi",
    "win32",
    "cpp20",
    "gaming",
    "winget"
)
$editArgs = @("repo", "edit", $FullRepo, "--description", $repoDescription)
foreach ($topic in $topics) {
    $editArgs += @("--add-topic", $topic)
}
Invoke-GhRequired -ArgumentList $editArgs -FailureContext "Failed to update description and topics for $FullRepo" | Out-Null
Write-Host "Repository metadata updated." -ForegroundColor Green

# (e) Create or update GitHub Release v$Version
Write-Step "Publishing GitHub Release $Tag"
$releaseNotesTemplate = @'
## OpenMic {{TAG}}

Ultra-lightweight native Windows (C++20 Win32) voice-activated Push-to-Talk utility built for competitive games (Deadlock, CS2, Overwatch, Valorant, Apex Legends, Marvel Rivals).

### Highlights
- **Smart Click-Filtering DSP VAD:** Zero-allocation 80 Hz high-pass filter, vocal-band vs. high-frequency transient ratio, mechanical click rejection, dual-threshold hysteresis, hold tail, max-hold watchdog, and 3-second ambient auto-calibration.
- **Game-Safe Input Engine:** Lock-free keyboard hook with on-demand mouse hook, Focus-Scoped Target Games matching, same-key PTT/Mute swallow, printable-key Chat-Guard (`Enter`/`Esc`), hold-to-cough-mute, and crash/shutdown key-release safety.
- **Pre-Warmed WASAPI Audio Cues & Click-Through Corner HUD:** Built-in 48 kHz stereo PCM chimes (custom `.wav` supported) and a premultiplied-ARGB corner HUD pill (`Off` / `Muted Only` / `Always`).
- **Studio UX:** Hardware dark studio UI with real-time oscilloscope, hover tooltips, scroll-wheel slider fine-tuning, right-click default reset / target undo, and CLI automation (`--minimized`, `--toggle-mute`, `--quit`, `--version`, `--self-test`).

### Measured Footprint (x64 Release)
- **Standalone binary:** `411.5 KB` (`open-mic.exe`, zero third-party runtime DLLs)
- **Tray minimized:** `0.00%` CPU · `0.55 MB` Working Set / `2.73 MB` Private
- **Studio open (live 30 fps scope):** `1.87%` 1-core (`0.094%` Task Manager) · `25.26 MB` Working Set / `9.36 MB` Private
- **VAD DSP CPU:** `1.54 µs/frame` (`0.0154%` of 1 CPU core at 48 kHz / 10 ms frames)
- **Mouse hook wakeups:** `0/sec` when using a keyboard mute key (on-demand `WH_MOUSE_LL`)

### Install
```powershell
winget install NessDan.OpenMic
```
Or extract `{{ZIP_NAME}}` and run `open-mic.exe`.

**SHA-256 (`{{ZIP_NAME}}`):** `{{SHA256}}`
'@
$releaseNotes = $releaseNotesTemplate.Replace('{{TAG}}', $Tag).Replace('{{ZIP_NAME}}', $ZipName).Replace('{{SHA256}}', $zipSha256)

$releaseView = Invoke-External -FilePath "gh" -ArgumentList @("release", "view", $Tag, "--repo", $FullRepo)
if ($releaseView.ExitCode -eq 0) {
    Write-Host "Release $Tag already exists; uploading $ZipName with --clobber..."
    Invoke-GhRequired -ArgumentList @("release", "upload", $Tag, $ZipPath, "--repo", $FullRepo, "--clobber") -FailureContext "Failed to upload asset to existing release $Tag" | Out-Null
} else {
    $notesFile = New-TempUtf8File -Content $releaseNotes
    try {
        Invoke-GhRequired -ArgumentList @(
            "release", "create", $Tag, $ZipPath,
            "--repo", $FullRepo,
            "--title", "OpenMic $Tag",
            "--notes-file", $notesFile
        ) -FailureContext "Failed to create GitHub release $Tag" | Out-Null
    }
    finally {
        Remove-Item -LiteralPath $notesFile -Force -ErrorAction SilentlyContinue
    }
}
Write-Host "GitHub Release $Tag is live: https://github.com/$FullRepo/releases/tag/$Tag" -ForegroundColor Green

# (f) Submit WinGet manifest PR to microsoft/winget-pkgs
Write-Step "Submitting NessDan.OpenMic $Version to $UpstreamWingetRepo"
$prTitle = "New package: NessDan.OpenMic version $Version"

if (Get-Command wingetcreate -ErrorAction SilentlyContinue) {
    Write-Host "Found wingetcreate on PATH; submitting via wingetcreate..."
    $wcRes = Invoke-External -FilePath "wingetcreate" -ArgumentList @("submit", "--prtitle", $prTitle, $ManifestDir)
    if ($wcRes.Output) {
        Write-Host $wcRes.Output
    }
    if ($wcRes.ExitCode -ne 0) {
        Write-Error "wingetcreate submit failed with exit code $($wcRes.ExitCode)."
        exit 1
    }
    Write-Host "WinGet PR submitted via wingetcreate." -ForegroundColor Green
    exit 0
}

Write-Host "wingetcreate not found; submitting via pure gh api (no 3 GB git clone)..."

# Ensure fork exists
$forkCheck = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo", "--silent")
$newlyForked = $false
if ($forkCheck.ExitCode -ne 0) {
    Write-Host "Forking $UpstreamWingetRepo to $ForkWingetRepo..."
    Invoke-GhRequired -ArgumentList @("repo", "fork", $UpstreamWingetRepo, "--clone=false") -FailureContext "Failed to fork $UpstreamWingetRepo" | Out-Null
    $newlyForked = $true

    $forkReady = $false
    for ($attempt = 1; $attempt -le 15; $attempt++) {
        Start-Sleep -Seconds 2
        $probe = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo", "--silent")
        if ($probe.ExitCode -eq 0) {
            $forkReady = $true
            break
        }
    }
    if (-not $forkReady) {
        throw "Timed out waiting for fork $ForkWingetRepo to become ready on GitHub."
    }
}

$defaultBranch = (Invoke-GhRequired -ArgumentList @("api", "repos/$UpstreamWingetRepo", "--jq", ".default_branch") -FailureContext "Failed to query default branch of $UpstreamWingetRepo").Trim()
if ([string]::IsNullOrWhiteSpace($defaultBranch)) {
    $defaultBranch = "master"
}

if (-not $newlyForked) {
    # Keep existing fork synced with upstream master so base commit/tree exist in the fork
    $syncTmp = New-TempUtf8File -Content (@{ branch = $defaultBranch } | ConvertTo-Json -Compress)
    try {
        $null = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo/merge-upstream", "-X", "POST", "--input", $syncTmp)
    }
    finally {
        Remove-Item -LiteralPath $syncTmp -Force -ErrorAction SilentlyContinue
    }
}

$baseCommitSha = (Invoke-GhRequired -ArgumentList @("api", "repos/$UpstreamWingetRepo/git/ref/heads/$defaultBranch", "--jq", ".object.sha") -FailureContext "Failed to read HEAD SHA of $UpstreamWingetRepo/$defaultBranch").Trim()
$baseTreeSha = (Invoke-GhRequired -ArgumentList @("api", "repos/$UpstreamWingetRepo/git/commits/$baseCommitSha", "--jq", ".tree.sha") -FailureContext "Failed to read base tree SHA for $baseCommitSha").Trim()

# Confirm fork can see upstream base commit (fall back to fork HEAD if upstream moved mid-flight)
$forkCommitProbe = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo/git/commits/$baseCommitSha", "--silent")
if ($forkCommitProbe.ExitCode -ne 0) {
    $baseCommitSha = (Invoke-GhRequired -ArgumentList @("api", "repos/$ForkWingetRepo/git/ref/heads/$defaultBranch", "--jq", ".object.sha") -FailureContext "Failed to read fork HEAD SHA").Trim()
    $baseTreeSha = (Invoke-GhRequired -ArgumentList @("api", "repos/$ForkWingetRepo/git/commits/$baseCommitSha", "--jq", ".tree.sha") -FailureContext "Failed to read fork base tree SHA").Trim()
}

$manifestFiles = @(
    "NessDan.OpenMic.yaml",
    "NessDan.OpenMic.installer.yaml",
    "NessDan.OpenMic.locale.en-US.yaml"
)

$treeEntries = @()
foreach ($fileName in $manifestFiles) {
    $localPath = Join-Path $ManifestDir $fileName
    if (-not (Test-Path -LiteralPath $localPath)) {
        throw "Expected manifest file missing: $localPath"
    }
    $bytes = [System.IO.File]::ReadAllBytes($localPath)
    $base64 = [System.Convert]::ToBase64String($bytes)
    $blobSha = Invoke-GhApiJson -Endpoint "repos/$ForkWingetRepo/git/blobs" -Method "POST" -Body @{
        content  = $base64
        encoding = "base64"
    } -Jq ".sha"

    $treeEntries += @{
        path = "manifests/n/NessDan/OpenMic/$Version/$fileName"
        mode = "100644"
        type = "blob"
        sha  = $blobSha
    }
}

$newTreeSha = Invoke-GhApiJson -Endpoint "repos/$ForkWingetRepo/git/trees" -Method "POST" -Body @{
    base_tree = $baseTreeSha
    tree      = @($treeEntries)
} -Jq ".sha"

$newCommitSha = Invoke-GhApiJson -Endpoint "repos/$ForkWingetRepo/git/commits" -Method "POST" -Body @{
    message = $prTitle
    tree    = $newTreeSha
    parents = @($baseCommitSha)
} -Jq ".sha"

$branchName = "nessdan-openmic-$Version"
$refCheck = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo/git/ref/heads/$branchName", "--silent")
if ($refCheck.ExitCode -eq 0) {
    Invoke-GhApiJson -Endpoint "repos/$ForkWingetRepo/git/refs/heads/$branchName" -Method "PATCH" -Body @{
        sha   = $newCommitSha
        force = $true
    } | Out-Null
} else {
    Invoke-GhApiJson -Endpoint "repos/$ForkWingetRepo/git/refs" -Method "POST" -Body @{
        ref = "refs/heads/$branchName"
        sha = $newCommitSha
    } | Out-Null
}

$existingPr = (Invoke-GhRequired -ArgumentList @(
    "pr", "list",
    "--repo", $UpstreamWingetRepo,
    "--head", "${RepoOwner}:$branchName",
    "--state", "open",
    "--json", "url",
    "--jq", ".[0].url // empty"
) -FailureContext "Failed to check existing WinGet pull requests").Trim()

if (-not [string]::IsNullOrWhiteSpace($existingPr) -and $existingPr -ne "null") {
    Write-Host "Updated existing WinGet PR branch '$branchName': $existingPr" -ForegroundColor Green
    exit 0
}

$prBodyTemplate = @'
### Package Submission
- **PackageIdentifier:** `NessDan.OpenMic`
- **PackageVersion:** `{{VERSION}}`
- **Project:** https://github.com/{{FULL_REPO}}
- **Release:** https://github.com/{{FULL_REPO}}/releases/tag/{{TAG}}

### Verification Checklist
- [x] Manifest validated locally with `winget validate --manifest winget\manifests\n\NessDan\OpenMic\{{VERSION}}`
- [x] Installer archive SHA-256 verified against GitHub Release asset (`{{SHA256}}`)
- [x] Portable zip archive exposes `open-mic.exe` with command alias `open-mic`
'@
$prBody = $prBodyTemplate.Replace('{{VERSION}}', $Version).Replace('{{FULL_REPO}}', $FullRepo).Replace('{{TAG}}', $Tag).Replace('{{SHA256}}', $zipSha256)

$prBodyFile = New-TempUtf8File -Content $prBody
try {
    $prUrl = (Invoke-GhRequired -ArgumentList @(
        "pr", "create",
        "--repo", $UpstreamWingetRepo,
        "--head", "${RepoOwner}:$branchName",
        "--base", $defaultBranch,
        "--title", $prTitle,
        "--body-file", $prBodyFile
    ) -FailureContext "Failed to open pull request against $UpstreamWingetRepo").Trim()
}
finally {
    Remove-Item -LiteralPath $prBodyFile -Force -ErrorAction SilentlyContinue
}

Write-Host "WinGet PR opened: $prUrl" -ForegroundColor Green
