# Makes a new Coal release: version number, build, installer, signature, upload to CoalStudio.gg.
# Run it with "Publish Update.bat" (double-click) in the Coal App Source folder.
#   -PackOnly   build the installer but don't upload it (to try it on this PC first)
#   -NoBuild    reuse the last build (only for re-packing; the version must already be set)
#   -NewVersion 0.5.1 -Notes "First change|Second change"   skip the questions
#   -NoPause    don't wait for Enter at the end
param([switch]$PackOnly, [switch]$NoBuild, [string]$NewVersion = '', [string]$Notes = '', [switch]$NoPause)

$ErrorActionPreference = 'Continue'
$Source = Split-Path $PSScriptRoot -Parent                     # ...\Coal App Source
$Website = Join-Path (Split-Path $Source -Parent) 'Coal Website' # ...\Coal Website (the Hub engine lives there)
$Dist = Join-Path $Source 'dist'
$Tool = Join-Path $PSScriptRoot 'release-tool.mjs'
$VersionFile = Join-Path $Source 'frontend\utility\CoalAccount.hpp'
$KeyHeader = Join-Path $Source 'frontend\utility\CoalUpdateKey.h'
$log = Join-Path $Source 'release.log'
"Coal release started $(Get-Date)" | Out-File $log -Encoding utf8

function Say($t) { Write-Host $t -ForegroundColor Cyan; $t | Out-File $log -Append -Encoding utf8 }
function Fail($t) { Write-Host ""; Write-Host $t -ForegroundColor Red; "RELEASE FAILED: $t" | Out-File $log -Append -Encoding utf8; if (-not $NoPause) { Read-Host "Press Enter to close" }; exit 1 }
function Done { if (-not $NoPause) { Read-Host "Press Enter to close" } }
function RunNode([string[]]$a) {
    & node @a 2>&1 | ForEach-Object { $l = "$_"; Write-Host $l; Add-Content -Path $log -Value $l -Encoding utf8 }
    if ($LASTEXITCODE -ne 0) { Fail "That step failed. See release.log." }
}

# ---- tools ----
if (-not (Get-Command node -ErrorAction SilentlyContinue)) { Fail "Node.js isn't installed (needed to sign and to ship Coal's engine)." }
$iscc = @("${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe", "$env:ProgramFiles\Inno Setup 6\ISCC.exe", "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { Fail "Inno Setup 6 isn't installed. Install it (free) from https://jrsoftware.org/isdl.php, or run: winget install JRSoftware.InnoSetup  Then run this again." }
if (-not (Test-Path (Join-Path $Website 'engine\engine.mjs'))) { Fail "Couldn't find Coal's engine in $Website." }

# ---- release key (first time: made here, kept in your user folder, never in the source) ----
Say "Checking the release key..."
RunNode @($Tool, 'setup', $KeyHeader)

# ---- version ----
$hpp = Get-Content $VersionFile -Raw
if ($hpp -notmatch '#define COAL_VERSION "(\d+)\.(\d+)\.(\d+)"') { Fail "Couldn't read COAL_VERSION from $VersionFile" }
$current = "$($Matches[1]).$($Matches[2]).$($Matches[3])"
$next = "$($Matches[1]).$($Matches[2]).$([int]$Matches[3] + 1)"
if ($NoBuild) {
    $version = $current
} else {
    $answer = if ($NewVersion) { $NewVersion } else { Read-Host "This build is $current. New version number (press Enter for $next)" }
    $version = if ($answer.Trim()) { $answer.Trim() } else { $next }
    if ($version -notmatch '^\d+\.\d+\.\d+$') { Fail "Use a number like $next." }
    $hpp = $hpp -replace '#define COAL_VERSION "\d+\.\d+\.\d+"', "#define COAL_VERSION `"$version`""
    [IO.File]::WriteAllText($VersionFile, $hpp)
}
Say "Releasing Coal $version"

# ---- what's new ----
$notesFile = Join-Path $Dist "notes-$version.txt"
New-Item -ItemType Directory -Force $Dist | Out-Null
if ($Notes) {
    [IO.File]::WriteAllLines($notesFile, [string[]]($Notes -split '\|' | ForEach-Object { $_.Trim() } | Where-Object { $_ }))
} elseif (-not $NoBuild) {
    Write-Host "What's new in $version? One change per line (people see this in the update window). Empty line to finish:" -ForegroundColor Yellow
    $lines = @()
    while ($true) { $l = Read-Host " "; if (-not $l.Trim()) { break }; $lines += $l.Trim() }
    [IO.File]::WriteAllLines($notesFile, [string[]]$lines)
}

# ---- close the Coal you're testing from this folder (the build replaces its files) ----
$devCoal = Join-Path $Source 'Coal'
$running = Get-Process obs64 -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($devCoal, [StringComparison]::OrdinalIgnoreCase) }
if ($running) {
    Say "Closing Coal so it can be rebuilt..."
    $running | ForEach-Object { [void]$_.CloseMainWindow() }
    $running | Wait-Process -Timeout 20 -ErrorAction SilentlyContinue
    $running | Where-Object { -not $_.HasExited } | Stop-Process -Force -ErrorAction SilentlyContinue
}

# ---- build ----
if (-not $NoBuild) {
    Say "Building Coal $version (this takes a few minutes)..."
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $Source 'Build Coal.ps1') -NoPause
    $built = Select-String -Path (Join-Path $Source 'build.log') -Pattern 'PUBLISH OK' -Quiet
    if (-not $built) { Fail "The build didn't finish. See build.log." }
}

# ---- stage: the app + the engine (Coal Hub, AI clips) + Node ----
$stage = Join-Path $Dist 'stage'
Say "Gathering files..."
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force "$stage\engine" | Out-Null
robocopy (Join-Path $Source 'Coal') "$stage\Coal" /MIR /XF *.pdb /R:2 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { Fail "Couldn't copy the app (robocopy $LASTEXITCODE)." }
foreach ($d in 'engine', 'clips', 'public', 'node_modules') {
    robocopy (Join-Path $Website $d) "$stage\engine\$d" /MIR /R:2 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { Fail "Couldn't copy $d (robocopy $LASTEXITCODE)." }
}
New-Item -ItemType Directory -Force "$stage\engine\scripts", "$stage\engine\tools" | Out-Null
Copy-Item (Join-Path $Website 'scripts\clip-test.mjs') "$stage\engine\scripts\"
if (Test-Path (Join-Path $Website 'tools\yt-dlp.exe')) { Copy-Item (Join-Path $Website 'tools\yt-dlp.exe') "$stage\engine\tools\" }
Copy-Item (Join-Path $Website 'package.json') "$stage\engine\"
Copy-Item (Get-Command node).Source "$stage\engine\node.exe"

# ---- installer ----
RunNode @($Tool, 'terms', (Join-Path $Website 'src\legal.js'), (Join-Path $PSScriptRoot 'terms.txt'))
Say "Making the installer..."
& $iscc "/DCoalVersion=$version" "/DStage=$stage" "/DOut=$Dist" (Join-Path $PSScriptRoot 'Coal.iss') 2>&1 | ForEach-Object { Add-Content -Path $log -Value "$_" -Encoding utf8 }
if ($LASTEXITCODE -ne 0) { Fail "Inno Setup couldn't make the installer. See release.log." }
$installer = Join-Path $Dist "Coal-Setup-$version.exe"
if (-not (Test-Path $installer)) { Fail "The installer wasn't made: $installer" }

# ---- sign ----
$manifest = Join-Path $Dist "Coal-Setup-$version.json"
RunNode @($Tool, 'sign', $installer, $version, $notesFile, $manifest)

if ($PackOnly) {
    Say ""
    Say "Installer ready (not uploaded): $installer"
    "RELEASE PACKED $version $(Get-Date)" | Out-File $log -Append -Encoding utf8
    Done
    exit 0
}

# ---- upload ----
RunNode @($Tool, 'upload', $manifest, $installer)

# ---- tidy up: keep only this release's installer in dist (CoalStudio.gg has its own copy) ----
Remove-Item -Recurse -Force $stage -ErrorAction SilentlyContinue
Get-ChildItem $Dist -File | Where-Object { $_.Name -notlike "*-$version.*" } | Remove-Item -Force -ErrorAction SilentlyContinue

Say ""
Say "Coal $version is out. Everyone gets the update prompt the next time they open Coal."
Say "The installer is also at coalstudio.gg/download/latest, and a copy is in: $installer"
"RELEASE OK $version $(Get-Date)" | Out-File $log -Append -Encoding utf8
Done
