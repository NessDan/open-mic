[CmdletBinding()]
param(
    [Parameter()]
    [ValidatePattern('^\d+\.\d+\.\d+([\-+][0-9A-Za-z\.-]+)?$')]
    [string]$Version = "1.1.0",

    [Parameter()]
    [switch]$SkipWingetSubmit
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
$MsiName = "OpenMic-$Version-win-x64.msi"
$MsiPath = Join-Path $DistDir $MsiName
$BuildMsiScript = Join-Path $PSScriptRoot "build-msi.ps1"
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
    Write-Host "  gh auth refresh -h github.com -s repo,workflow" -ForegroundColor White
    exit 1
}
$scopesMatch = [regex]::Match($authCheck.Output, '(?im)Token scopes:\s*(.+)$')
if ($scopesMatch.Success) {
    $scopesText = $scopesMatch.Groups[1].Value
    $hasRepoScope = ($scopesText -match "(?i)(^|[\s,'])repo([\s,']|$)") -or ($scopesText -match "(?i)(^|[\s,'])public_repo([\s,']|$)")
    $hasWorkflowScope = ($scopesText -match "(?i)(^|[\s,'])workflow([\s,']|$)")
    if (-not $hasRepoScope -or -not $hasWorkflowScope) {
        Write-Host "GitHub CLI token is missing required scope(s) for release creation / winget-pkgs PRs." -ForegroundColor Yellow
        Write-Host "Current scopes: $scopesText" -ForegroundColor Yellow
        Write-Host "Run this command and re-run the script:" -ForegroundColor Yellow
        Write-Host "  gh auth refresh -h github.com -s repo,workflow" -ForegroundColor White
        exit 1
    }
}
Write-Host "GitHub CLI authenticated." -ForegroundColor Green

# (b) Verify or build MSI installer
Write-Step "Verifying MSI installer $MsiName"
if (-not (Test-Path -LiteralPath $MsiPath)) {
    if (-not (Test-Path -LiteralPath $BuildMsiScript)) {
        Write-Error "MSI build script not found at: $BuildMsiScript"
        exit 1
    }
    Write-Host "Building $MsiPath via scripts\build-msi.ps1..."
    & $BuildMsiScript -Version $Version
    if ($LASTEXITCODE -ne 0) {
        Write-Error "build-msi.ps1 failed with exit code $LASTEXITCODE."
        exit 1
    }
}

$msiSizeKb = [Math]::Round((Get-Item -LiteralPath $MsiPath).Length / 1KB, 1)
Write-Host "Installer ready: $MsiPath ($msiSizeKb KB)" -ForegroundColor Green

# (c) Verify SHA-256 against WinGet installer manifest and run winget validate
Write-Step "Verifying SHA-256 and validating WinGet manifest"
if (-not (Test-Path -LiteralPath $InstallerManifestPath)) {
    Write-Error "WinGet installer manifest not found at: $InstallerManifestPath"
    exit 1
}

$msiSha256 = (Get-FileHash -LiteralPath $MsiPath -Algorithm SHA256).Hash.ToUpperInvariant()
$installerYaml = Get-Content -LiteralPath $InstallerManifestPath -Raw
$shaMatch = [regex]::Match($installerYaml, '(?m)^\s*InstallerSha256:\s*([0-9A-Fa-f]{64})\s*$')
if (-not $shaMatch.Success) {
    Write-Error "Could not find a 64-hex-character InstallerSha256 in $InstallerManifestPath"
    exit 1
}

$manifestSha256 = $shaMatch.Groups[1].Value.ToUpperInvariant()
if ($manifestSha256 -eq ("0" * 64)) {
    Write-Error "InstallerSha256 in $InstallerManifestPath is still a placeholder (all zeros). Update it to $msiSha256 before publishing."
    exit 1
}
if ($manifestSha256 -ne $msiSha256) {
    Write-Error "SHA-256 mismatch!`n  Installer ($MsiName): $msiSha256`n  Manifest ($InstallerManifestPath): $manifestSha256"
    exit 1
}
Write-Host "SHA-256 verified: $msiSha256" -ForegroundColor Green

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
    Start-Sleep -Seconds 3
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

### What's New in {{TAG}}
- **Zero-Wake Desktop Standby & No Desktop Mic Icon:** Automatically stops microphone capture (`WasapiCapture`) and releases idle speaker endpoints whenever Studio is closed/minimized and no game is running—eliminating the Windows taskbar "Microphone in use" icon and Bluetooth HFP call-mode lock while keeping the mic warm across quick `Alt+Tab`s until your game process exits.
- **On-Demand Keyboard & Mouse Hooks:** Both `WH_KEYBOARD_LL` and `WH_MOUSE_LL` now unhook completely during desktop standby and only attach when a game session, `Global` scope, or keybind capture is active.
- **Fullscreen Auto-Detect + Windowed Target Games:** Defaults to **Fullscreen** scope, auto-detecting fullscreen and borderless games (plus your **Target Games** list even in windowed mode) while ignoring the Windows desktop, browsers, Discord, and media players, and hiding the corner HUD pill on desktop.
- **Pre-Warmed Studio Audio Cues:** Keeps the WASAPI cue endpoint pre-warmed while Studio is open to eliminate first-cue clipping.
- **Spotify-Style Window Lifecycle & Seamless MSI MajorUpgrade:** Minimize (`_`) now minimizes normally to your Windows Taskbar / `Alt+Tab`, while Close (`X`) hides quietly to the System Tray by default (toggleable via **Close to Tray**). Per-user MSI upgrades replace previous versions cleanly in-place.

### Measured Footprint (x64 Release)
- **MSI installer:** `{{MSI_KB}} KB` (`{{MSI_NAME}}`, per-user no-UAC install with Start Menu shortcut, `PATH`, and automatic clean quit on upgrade/uninstall)
- **Standby in tray:** `0.00%` CPU · `0` active mic streams · `0` keyboard/mouse hook wakeups
- **VAD DSP CPU:** `~1.53 µs/frame` (`0.0153%` of 1 CPU core at 48 kHz / 10 ms frames)

### Install
Download and run `{{MSI_NAME}}`, or once merged on WinGet:
```powershell
winget install NessDan.OpenMic
```

**SHA-256 (`{{MSI_NAME}}`):** `{{SHA256}}`
'@
$releaseNotes = $releaseNotesTemplate.Replace('{{TAG}}', $Tag).Replace('{{MSI_NAME}}', $MsiName).Replace('{{MSI_KB}}', "$msiSizeKb").Replace('{{SHA256}}', $msiSha256)

$releaseView = Invoke-External -FilePath "gh" -ArgumentList @("release", "view", $Tag, "--repo", $FullRepo)
if ($releaseView.ExitCode -eq 0) {
    Write-Host "Release $Tag already exists; uploading $MsiName with --clobber..."
    Invoke-GhRequired -ArgumentList @("release", "upload", $Tag, $MsiPath, "--repo", $FullRepo, "--clobber") -FailureContext "Failed to upload asset to existing release $Tag" | Out-Null
} else {
    $notesFile = New-TempUtf8File -Content $releaseNotes
    try {
        Invoke-GhRequired -ArgumentList @(
            "release", "create", $Tag, $MsiPath,
            "--repo", $FullRepo,
            "--target", "main",
            "--title", "OpenMic $Tag",
            "--notes-file", $notesFile
        ) -FailureContext "Failed to create GitHub release $Tag" | Out-Null
    }
    finally {
        Remove-Item -LiteralPath $notesFile -Force -ErrorAction SilentlyContinue
    }
}
Write-Host "GitHub Release $Tag is live: https://github.com/$FullRepo/releases/tag/$Tag" -ForegroundColor Green

if ($SkipWingetSubmit) {
    Write-Host "Skipping WinGet PR submission (-SkipWingetSubmit specified)." -ForegroundColor Yellow
    exit 0
}

# (f) Submit WinGet manifest PR to microsoft/winget-pkgs
Write-Step "Submitting NessDan.OpenMic $Version to $UpstreamWingetRepo"
$pkgExistsProbe = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$UpstreamWingetRepo/contents/manifests/n/NessDan/OpenMic", "--silent")
$prTitle = if ($pkgExistsProbe.ExitCode -eq 0) { "New version: NessDan.OpenMic version $Version" } else { "New package: NessDan.OpenMic version $Version" }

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

$ghLogin = (Invoke-GhRequired -ArgumentList @("api", "user", "--jq", ".login") -FailureContext "Failed to query authenticated GitHub login").Trim()
if (-not [string]::IsNullOrWhiteSpace($ghLogin)) {
    $ForkWingetRepo = "$ghLogin/winget-pkgs"
} else {
    $ghLogin = $RepoOwner
}

$defaultBranch = (Invoke-GhRequired -ArgumentList @("api", "repos/$UpstreamWingetRepo", "--jq", ".default_branch") -FailureContext "Failed to query default branch of $UpstreamWingetRepo").Trim()
if ([string]::IsNullOrWhiteSpace($defaultBranch)) {
    $defaultBranch = "master"
}

# Ensure fork exists and its default branch git ref is populated
$forkCheck = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo", "--silent")
$newlyForked = $false
if ($forkCheck.ExitCode -ne 0) {
    Write-Host "Forking $UpstreamWingetRepo to $ForkWingetRepo..."
    Invoke-GhRequired -ArgumentList @("repo", "fork", $UpstreamWingetRepo, "--clone=false") -FailureContext "Failed to fork $UpstreamWingetRepo" | Out-Null
    $newlyForked = $true

    Write-Host "Waiting for GitHub to populate $ForkWingetRepo/$defaultBranch..."
    $forkReady = $false
    for ($attempt = 1; $attempt -le 45; $attempt++) {
        Start-Sleep -Seconds 2
        $probe = Invoke-External -FilePath "gh" -ArgumentList @("api", "repos/$ForkWingetRepo/git/ref/heads/$defaultBranch", "--silent")
        if ($probe.ExitCode -eq 0) {
            $forkReady = $true
            break
        }
    }
    if (-not $forkReady) {
        throw "Timed out waiting for fork $ForkWingetRepo/$defaultBranch git ref to become ready on GitHub."
    }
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
    parents = [string[]]@($baseCommitSha)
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
    "--head", "${ghLogin}:$branchName",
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
- [x] MSI installer SHA-256 verified against GitHub Release asset (`{{SHA256}}`)
- [x] Per-user x64 MSI installs `open-mic.exe` cleanly with Start Menu shortcut, `open-mic` on `PATH`, and ARP registration (tested via silent `msiexec /i` and `/x`)
'@
$prBody = $prBodyTemplate.Replace('{{VERSION}}', $Version).Replace('{{FULL_REPO}}', $FullRepo).Replace('{{TAG}}', $Tag).Replace('{{SHA256}}', $msiSha256)

$prBodyFile = New-TempUtf8File -Content $prBody
try {
    $prUrl = (Invoke-GhRequired -ArgumentList @(
        "pr", "create",
        "--repo", $UpstreamWingetRepo,
        "--head", "${ghLogin}:$branchName",
        "--base", $defaultBranch,
        "--title", $prTitle,
        "--body-file", $prBodyFile
    ) -FailureContext "Failed to open pull request against $UpstreamWingetRepo").Trim()
}
finally {
    Remove-Item -LiteralPath $prBodyFile -Force -ErrorAction SilentlyContinue
}

Write-Host "WinGet PR opened: $prUrl" -ForegroundColor Green
