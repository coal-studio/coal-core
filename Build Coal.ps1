# Builds Coal on Windows. Run it with "Build Coal.bat" (double-click).
# Uses the newest Visual Studio with C++ installed (2026 or 2022) and its bundled CMake.
# The first run downloads OBS's prebuilt dependencies (Qt, the browser engine, FFmpeg): about 1 GB.
# Everything printed is also saved to build.log in this folder.

param([switch]$CopyOnly, [switch]$NoPause)

$ErrorActionPreference = 'Continue'
Set-Location $PSScriptRoot
$log = Join-Path $PSScriptRoot 'build.log'
"Coal build started $(Get-Date)" | Out-File $log -Encoding utf8

function Say($text) { Write-Host $text -ForegroundColor Cyan; $text | Out-File $log -Append -Encoding utf8 }
function Fail($text) {
    Write-Host ""
    Write-Host $text -ForegroundColor Red
    $text | Out-File $log -Append -Encoding utf8
    Write-Host "The full output is in build.log."
    Read-Host "Press Enter to close"
    exit 1
}
function Run([string[]]$cmakeArgs) {
    # Show each line and append it to build.log (UTF-8). Nothing goes to the pipeline, so only the exit code is returned.
    & $script:cmake @cmakeArgs 2>&1 | ForEach-Object {
        $line = "$_"
        Write-Host $line
        Add-Content -Path $log -Value $line -Encoding utf8
    }
    return $LASTEXITCODE
}

# Copies the built app into "Coal" in this folder (the .exe needs its DLLs, plugins and data beside it)
# and writes launchers next to it.
function Publish-Coal {
    $src = Join-Path $PSScriptRoot 'build_x64\rundir\RelWithDebInfo'
    if (-not (Test-Path (Join-Path $src 'bin\64bit\obs64.exe'))) { Fail "There's no finished build yet. Run Build Coal.bat first." }
    $dest = Join-Path $PSScriptRoot 'Coal'
    # A running Coal locks its files, so the copy can't replace them. Check first.
    $running = Get-Process obs64 -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($dest, [StringComparison]::OrdinalIgnoreCase) }
    if ($running) { Fail "Coal is still open. Close it (and check the system tray), then run Copy Coal Here.bat." }
    Say "Copying the app to $dest ..."
    # /MIR keeps it an exact copy; skip debug symbols (.pdb) to save about 1 GB.
    # /R:2 /W:1: give up on a locked file after 2 quick retries instead of robocopy's default of waiting for days.
    robocopy $src $dest /MIR /XF *.pdb /R:2 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) {
        # The game-capture hook DLLs stay loaded inside running games/apps (Discord, games) after Coal closes.
        # If only those are locked, keep going: the old hook keeps working until the next copy.
        robocopy $src $dest /MIR /XF *.pdb graphics-hook*.dll /XD .git /R:2 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { Fail "Copying the app failed (robocopy code $LASTEXITCODE). Is Coal running? Close it and try again." }
        Write-Host "Note: the game capture hook is in use by a running game or app, so the old one was kept. That's fine." -ForegroundColor Yellow
    }
    $local = "@echo off`r`nREM Starts Coal logged in against your local server (run server\start-localhost.bat first).`r`nset COAL_API_BASE=http://localhost:8787`r`ncd /d `"%~dp0Coal\bin\64bit`"`r`nstart `"`" obs64.exe`r`n"
    $live = "@echo off`r`nREM Starts Coal against CoalStudio.gg.`r`ncd /d `"%~dp0Coal\bin\64bit`"`r`nstart `"`" obs64.exe`r`n"
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot 'Run Coal (localhost).bat'), $local)
    [IO.File]::WriteAllText((Join-Path $PSScriptRoot 'Run Coal.bat'), $live)
    Write-Host ""
    Write-Host "Coal is ready: $dest\bin\64bit\obs64.exe" -ForegroundColor Green
    Write-Host "Test it: run server\start-localhost.bat, then double-click 'Run Coal (localhost).bat' in this folder."
    "PUBLISH OK $(Get-Date)" | Out-File $log -Append -Encoding utf8
}

if ($CopyOnly) {
    Publish-Coal
    Read-Host "Press Enter to close"
    exit 0
}

# Visual Studio with the C++ tools
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) { Fail "Visual Studio isn't installed. Install Visual Studio 2026 Community with 'Desktop development with C++'." }
$vs = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json | ConvertFrom-Json | Select-Object -First 1
if (-not $vs) { Fail "Visual Studio is missing the C++ tools. In the Visual Studio Installer, add 'Desktop development with C++'." }
$major = $vs.installationVersion.Split('.')[0]
switch ($major) {
    '18' { $generator = 'Visual Studio 18 2026' }
    '17' { $generator = 'Visual Studio 17 2022' }
    default { Fail "Visual Studio $($vs.installationVersion) isn't supported. Use Visual Studio 2022 or 2026." }
}
Say "Using $($vs.displayName) ($($vs.installationVersion))"

# CMake: the one bundled with Visual Studio, else one on PATH
$script:cmake = Join-Path $vs.installationPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path $script:cmake)) {
    $onPath = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $onPath) { Fail "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    $script:cmake = $onPath.Source
}

# The browser plugin, websocket plugin and camera library live in separate repos. If they're missing
# and coal-missing-plugins.zip is here, unpack it (overwrites nothing else).
if (-not (Test-Path 'plugins\obs-browser\CMakeLists.txt') -and (Test-Path 'coal-missing-plugins.zip')) {
    Say "Unpacking the browser plugin, websocket plugin and camera library..."
    Expand-Archive -Path 'coal-missing-plugins.zip' -DestinationPath '.' -Force
}

# Source sanity check: the browser plugin must be in the folder (it runs every Coal overlay)
if (-not (Test-Path 'plugins\obs-browser\CMakeLists.txt')) {
    Fail "plugins\obs-browser is empty. Use the full Coal source zip (it includes the browser plugin)."
}

# A folder from an older Visual Studio can't be reused
$cacheFile = 'build_x64\CMakeCache.txt'
if ((Test-Path $cacheFile) -and -not (Select-String -Path $cacheFile -Pattern "CMAKE_GENERATOR:INTERNAL=$generator" -SimpleMatch -Quiet)) {
    Say "Clearing an old build folder made with a different Visual Studio..."
    Remove-Item -Recurse -Force build_x64
}

Say ""
Say "Step 1 of 2: setting up the build. The first time downloads about 1 GB, so give it a few minutes."
$code = Run @('-S', '.', '-B', 'build_x64', '-G', $generator, '-A', 'x64',
    '-DCMAKE_BUILD_TYPE=RelWithDebInfo',
    '-DENABLE_BROWSER=ON',
    '-DVIRTUALCAM_GUID=A3FCE0F5-3493-419F-958A-ABA1250EC20B',
    '-DCMAKE_COMPILE_WARNING_AS_ERROR=OFF',
    '-DENABLE_CCACHE=OFF')
if ($code -ne 0) { Fail "Setup failed (step 1)." }

Say ""
Say "Step 2 of 2: compiling. The first build takes 10 to 40 minutes depending on your PC."
$code = Run @('--build', 'build_x64', '--config', 'RelWithDebInfo', '--parallel')
if ($code -ne 0) {
    # Parallel builds sometimes trip over a shared file (the virtual camera's 32-bit part builds alongside);
    # a second pass usually just finishes. Real compile errors fail again here.
    Say ""
    Say "Compiling hit an error; trying once more (this is often just two build steps colliding)..."
    $code = Run @('--build', 'build_x64', '--config', 'RelWithDebInfo')
}
if ($code -ne 0) { Fail "Compiling failed (step 2)." }

$exe = Join-Path $PSScriptRoot 'build_x64\rundir\RelWithDebInfo\bin\64bit\obs64.exe'
if (-not (Test-Path $exe)) { Fail "The build finished but obs64.exe isn't where expected: $exe" }
"BUILD OK $(Get-Date)" | Out-File $log -Append -Encoding utf8
Publish-Coal
if (-not $NoPause) { Read-Host "Press Enter to close" }
