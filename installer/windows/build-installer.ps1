# installer/build-installer.ps1
# Compiles rhodesia for any 64-bit PC (in build\portable, leaving build\ as it
# is) and packages it with libs\ using Inno Setup.
#
# Output: installer/windows/Output/rhodesia-setup-<version>.exe

[CmdletBinding()]
param(
    [string]$InnoSetupPath,                 # autodetect if empty
    [switch]$Clean                          # wipe staging/ first
)

$ErrorActionPreference = "Stop"

# Paths (absolute, computed once)
$ScriptDir  = (Resolve-Path $PSScriptRoot).Path
$RepoRoot   = (Resolve-Path (Join-Path $ScriptDir "..\..")).Path
$StagingDir = Join-Path $ScriptDir "staging"
$SrcDir     = Join-Path $StagingDir "src"
$BuildDir   = Join-Path $SrcDir "build"
$OutputDir  = Join-Path $ScriptDir "Output"
$IssPath    = Join-Path $ScriptDir "rhodesia.iss"

function Write-Step {
    param([string]$Message)
    Write-Host ""
    Write-Host "=== $Message ===" -ForegroundColor Cyan
}

function Find-InnoSetup {
    param([string]$Hint)
    if ($Hint) {
        if (Test-Path $Hint) { return $Hint }
        throw "ISCC.exe not found at '$Hint'."
    }
    $candidates = @(
        (Join-Path $env:ProgramFiles "Inno Setup 6\ISCC.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "Inno Setup 6\ISCC.exe"),
        (Join-Path $env:ProgramFiles "Inno Setup 5\ISCC.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "Inno Setup 5\ISCC.exe")
    )
    foreach ($p in $candidates) {
        if ($p -and (Test-Path $p)) { return $p }
    }
    $fromPath = Get-Command "ISCC.exe" -ErrorAction SilentlyContinue
    if ($fromPath) { return $fromPath.Source }
    return $null
}

try {
    Write-Step "Checking prerequisites"
    $iscc = Find-InnoSetup -Hint $InnoSetupPath
    if (-not $iscc) {
        throw "ISCC.exe not found. Install Inno Setup 6 from https://jrsoftware.org/isinfo.php or pass -InnoSetupPath."
    }
    Write-Host "  Inno Setup: $iscc"

    if ($Clean -and (Test-Path $StagingDir)) {
        Write-Step "Cleaning staging directory"
        Remove-Item -Recurse -Force $StagingDir
    }

    Write-Step "Compiling a portable build"
    $portableDir = Join-Path $RepoRoot "build\portable"
    & cmake -S $RepoRoot -B $portableDir -G "MinGW Makefiles" -DRHODESIA_NATIVE=OFF
    if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed." }
    & cmake --build $portableDir
    if ($LASTEXITCODE -ne 0) { throw "Compilation failed." }
    New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
    Copy-Item -Path (Join-Path $portableDir "rhodesia.exe") -Destination $BuildDir -Force
    Copy-Item -Path (Join-Path $portableDir "rhodesia_sqlite.dll") -Destination $BuildDir -Force

    Write-Step "Staging support files from local checkout"
    New-Item -ItemType Directory -Force -Path $SrcDir | Out-Null
    Copy-Item -Path (Join-Path $RepoRoot "LICENSE")  -Destination (Join-Path $SrcDir "LICENSE")  -Force
    Copy-Item -Path (Join-Path $RepoRoot "README.md") -Destination (Join-Path $SrcDir "README.md") -Force
    $libsSrc = Join-Path $RepoRoot "libs"
    $libsDst = Join-Path $SrcDir "libs"
    if (Test-Path $libsSrc) {
        # Files removed from libs/ must not survive in a previous staging
        if (Test-Path $libsDst) { Remove-Item -Recurse -Force $libsDst }
        New-Item -ItemType Directory -Force -Path $libsDst | Out-Null
        Copy-Item -Path "$libsSrc\*" -Destination $libsDst -Recurse -Force
    }

    Write-Step "Running Inno Setup Compiler"
    New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
    Push-Location $ScriptDir
    try {
        & $iscc $IssPath
        if ($LASTEXITCODE -ne 0) { throw "ISCC failed." }
    } finally {
        Pop-Location
    }

    $version  = (Select-String -Path $IssPath -Pattern '#define MyAppVersion "([^"]+)"').Matches[0].Groups[1].Value
    $setupExe = Join-Path $OutputDir "rhodesia-setup-$version.exe"
    Write-Host ""
    if (Test-Path $setupExe) {
        $sizeMb = (Get-Item $setupExe).Length / 1MB
        Write-Host ("Done. Installer: {0}  ({1:N1} MB)" -f $setupExe, $sizeMb) -ForegroundColor Green
    } else {
        Write-Host "Done. Check $OutputDir for output files." -ForegroundColor Green
    }
} catch {
    Write-Host ""
    Write-Host "ERROR: $_" -ForegroundColor Red
    exit 1
}
