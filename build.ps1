param(
    [switch]$release,
    [switch]$clean
)

$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
# C++ toolchain (w64devkit = gcc, cmake): the project's own tools\, then the shared folder named by CPP_DEPS_DIR (w64devkit\ and cmake\ inside it), then PATH.
$toolDirs = @()
foreach ($toolRoot in @("$scriptDir\tools", $env:CPP_DEPS_DIR)) {
    if (-not $toolRoot) { continue }
    foreach ($sub in 'w64devkit', 'cmake') {
        if (Test-Path "$toolRoot\$sub\bin") { $toolDirs += "$toolRoot\$sub\bin" }
    }
}
if ($toolDirs.Count -gt 0) { $env:PATH = ($toolDirs -join ';') + ';' + $env:PATH }

# Debug (full logs/telemetry) is the default so incremental builds stay incremental:
# flipping the mode changes compile definitions and rebuilds every file.
$debugFlag = "ON"
$buildType = "Debug"
if ($release -or ($args -contains "--release")) {
    $debugFlag = "OFF"
    $buildType = "Release"
    Write-Host "[BUILD] Configuring in RELEASE mode (lean, silent). Switching modes triggers a full rebuild." -ForegroundColor Green
} else {
    Write-Host "[BUILD] DEBUG mode (default): full logs, incremental build. Pass -release for a lean build." -ForegroundColor Cyan
}

if ($clean) {
    if (Test-Path "$scriptDir\build_app") {
        Write-Host "[BUILD] Cleaning build_app directory..." -ForegroundColor Yellow
        Remove-Item -Recurse -Force "$scriptDir\build_app"
    }
}

cmake -B "$scriptDir\build_app" -G Ninja "-DCMAKE_BUILD_TYPE=$buildType" "-DENABLE_DEBUG=$debugFlag"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

cmake --build "$scriptDir\build_app"
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "`n[BUILD] Build successful! Game executables deployed to game/`n" -ForegroundColor Green
