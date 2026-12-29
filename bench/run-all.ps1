<#
.SYNOPSIS
  Build (optional), benchmark and conformance-test Rhodesia on Windows.

.DESCRIPTION
  1. Benchmarks: every bench\*.rho that has a bench\*.py twin is timed in the
     tree-walking Evaluator (--eval), in the default VM, and in Python.
  2. Conformance: every examples\**\*.rho is run in the Evaluator (--eval) and in the VM;
     their output must be identical unless the file is listed in
     bench\known-diffs.txt. A new difference fails the script (exit code 1).
     This is what stops the two engines drifting apart again.

.EXAMPLE
  .\bench\run-all.ps1 -Build            # configure + build with MinGW, then run everything
  .\bench\run-all.ps1 -SkipConformance  # benchmarks only
  .\bench\run-all.ps1 -Binary C:\path\rhodesia.exe -Runs 5
#>
[CmdletBinding()]
param(
    [string]$Binary = "",
    [switch]$Build,
    [switch]$SkipBench,
    [switch]$SkipConformance,
    [int]$Runs = 3,
    [int]$TimeoutSec = 20,
    [string]$Python = "python"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
if (-not $Binary) { $Binary = Join-Path $Root "build\rhodesia.exe" }

# ---------------------------------------------------------------- build
if ($Build) {
    # Default Chocolatey locations; add whatever is missing to this session's PATH.
    foreach ($dir in "C:\ProgramData\mingw64\mingw64\bin", "C:\Program Files\CMake\bin") {
        if ((Test-Path $dir) -and ($env:Path -notlike "*$dir*")) { $env:Path = "$dir;$env:Path" }
    }
    foreach ($tool in "g++", "cmake") {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) {
            throw "$tool not found. See 'Build on Windows (MinGW)' in README.md."
        }
    }
    Push-Location $Root
    try {
        cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
        if ($LASTEXITCODE) { throw "cmake configure failed" }
        cmake --build build -j 8
        if ($LASTEXITCODE) { throw "cmake build failed" }
    } finally { Pop-Location }
}
if (-not (Test-Path $Binary)) { throw "Binary not found: $Binary (use -Build, or -Binary <path>)" }

# ---------------------------------------------------------------- helpers
# Runs a process with a timeout; returns combined stdout+stderr, LF-normalised.
function Invoke-Rho {
    param([string[]]$ArgList, [string]$WorkDir, [string]$Exe = $Binary)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = ($ArgList | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.RedirectStandardInput = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()                       # interactive examples see EOF
    $out = $p.StandardOutput.ReadToEndAsync()
    $err = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch {}
        return "<<timeout after ${TimeoutSec}s>>"
    }
    return (($out.Result + $err.Result) -replace "`r`n", "`n")
}

function Measure-Seconds {
    param([scriptblock]$Block)
    $best = [double]::MaxValue
    for ($i = 0; $i -lt $Runs; $i++) {
        $t = (Measure-Command { & $Block | Out-Null }).TotalSeconds
        if ($t -lt $best) { $best = $t }
    }
    return $best
}

$failed = $false

# ---------------------------------------------------------------- benchmarks
if (-not $SkipBench) {
    Write-Host "`n== Benchmarks (best of $Runs, seconds; lower is better)" -ForegroundColor Cyan
    $hasPython = [bool](Get-Command $Python -ErrorAction SilentlyContinue)
    $rows = foreach ($rho in Get-ChildItem (Join-Path $Root "bench") -Filter *.rho | Sort-Object Name) {
        $name = $rho.BaseName
        $dir = $rho.DirectoryName
        $evalOut = Invoke-Rho -ArgList @("--eval", $rho.Name) -WorkDir $dir
        $vmOut   = Invoke-Rho -ArgList @($rho.Name) -WorkDir $dir
        $tEval = Measure-Seconds { Invoke-Rho -ArgList @("--eval", $rho.Name) -WorkDir $dir }
        $tVm   = Measure-Seconds { Invoke-Rho -ArgList @($rho.Name) -WorkDir $dir }
        $py = Join-Path $dir "$name.py"
        $tPy = $null; $pyOut = $null
        if ($hasPython -and (Test-Path $py)) {
            $pyOut = Invoke-Rho -Exe $Python -ArgList @($py) -WorkDir $dir
            $tPy = Measure-Seconds { Invoke-Rho -Exe $Python -ArgList @($py) -WorkDir $dir }
        }
        # Same answer in every engine, ignoring float formatting differences with Python.
        $sameVm = ($evalOut.Trim() -eq $vmOut.Trim())
        if (-not $sameVm) { $script:failed = $true }
        [pscustomobject]@{
            Case     = $name
            Evaluator = "{0:N2}" -f $tEval
            VM       = "{0:N2}" -f $tVm
            Python   = if ($null -ne $tPy) { "{0:N2}" -f $tPy } else { "-" }
            "VM/Python" = if ($tPy) { "{0:N1}x" -f ($tVm / $tPy) } else { "-" }
            "Eval==VM" = if ($sameVm) { "ok" } else { "DIFFERENT" }
        }
    }
    $rows | Format-Table -AutoSize
    Write-Host "Note: process start-up (~0.1 s on Windows) is included in every time."
}

# ---------------------------------------------------------------- conformance
if (-not $SkipConformance) {
    Write-Host "`n== Conformance: Evaluator (--eval) vs VM (default) on examples\" -ForegroundColor Cyan
    $known = @{}
    Get-Content (Join-Path $PSScriptRoot "known-diffs.txt") | ForEach-Object {
        $line = ($_ -replace '#.*$', '').Trim()
        if ($line) { $known[$line] = $true }
    }
    # Skipped: need a human, a network peer or leftover scratch files.
    $skip = 'interactive\.rho$|tcp_|udp_|\\_tmp\\|net_module'
    $files = Get-ChildItem (Join-Path $Root "examples") -Recurse -Filter *.rho |
             Where-Object { $_.FullName -notmatch $skip } | Sort-Object FullName

    $same = 0; $expected = 0; $unexpected = @(); $fixed = @()
    foreach ($f in $files) {
        $rel = $f.FullName.Substring($Root.Length + 1).Replace('\', '/')
        $a = Invoke-Rho -ArgList @("--eval", $f.Name) -WorkDir $f.DirectoryName
        $b = Invoke-Rho -ArgList @($f.Name) -WorkDir $f.DirectoryName
        $equal = ($a -eq $b)
        if ($equal -and $known.ContainsKey($rel)) { $fixed += $rel }
        elseif ($equal) { $same++ }
        elseif ($known.ContainsKey($rel)) { $expected++ }
        else { $unexpected += $rel }
    }

    # Examples write output files (svg, csv, ...) next to themselves; undo that.
    Push-Location $Root
    try {
        if (Test-Path (Join-Path $Root ".git")) {
            git checkout -- examples 2>$null
            git clean -fq -- examples 2>$null
        }
    } finally { Pop-Location }

    Write-Host ("identical: {0}   known differences: {1}   NEW differences: {2}" -f $same, $expected, $unexpected.Count)
    if ($fixed.Count) {
        Write-Host "These are listed in known-diffs.txt but now match; remove them:" -ForegroundColor Yellow
        $fixed | ForEach-Object { Write-Host "  $_" }
    }
    if ($unexpected.Count) {
        $failed = $true
        Write-Host "The Evaluator and the VM disagree on:" -ForegroundColor Red
        $unexpected | ForEach-Object { Write-Host "  $_" -ForegroundColor Red }
        Write-Host "Fix the VM (or, if the difference is intended, add the file to bench\known-diffs.txt with a reason)."
    }
}

if ($failed) { exit 1 }
Write-Host "`nOK" -ForegroundColor Green
