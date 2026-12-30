<#
.SYNOPSIS
  Compara Rhodesia VM vs Python en cada caso de banco de pruebas de bench\.

.DESCRIPTION
  Ejecuta cada bench\*.rho que tenga un bench\*.py gemelo en la VM de Rhodesia
  (default, sin --eval) y en Python, alternando N pasadas de cada uno. Informa
  la mediana y el rango intercuartil (IQR); si los rangos de ambos se solapan
  el caso queda como "tie". Se detiene si un programa termina con error.

.EXAMPLE
  .\bench\run.ps1
  .\bench\run.ps1 -Binary C:\path\rhodesia.exe -Runs 30
#>
[CmdletBinding()]
param(
    [string]$Binary = "",
    [string]$Python = "python",
    [int]$Runs = 15,
    [int]$TimeoutSec = 60
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot

if (-not $Binary) {
    $candidates = @(
        "$Root\build\rhodesia.exe",
        "$Root\build\rhodesia",
        "$Root\rhodesia.exe"
    )
    $Binary = $null
    foreach ($c in $candidates) { if (Test-Path $c) { $Binary = $c; break } }
}
if (-not $Binary -or -not (Test-Path $Binary)) {
    throw "rhodesia binary not found. Pass -Binary <path> or build it first. Tried: $($candidates -join ', ')"
}
if (-not (Get-Command $Python -ErrorAction SilentlyContinue)) {
    $Python = "python"
    if (-not (Get-Command $Python -ErrorAction SilentlyContinue)) {
        throw "python not found."
    }
}

# Wall-clock seconds of one run.
function Measure-Run {
    param([string]$Exe, [string]$Script, [string]$WorkDir)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = '"' + $Script + '"'
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    $p = [System.Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    $out = $p.StandardOutput.ReadToEndAsync()
    $err = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch {}
        throw "$Script did not finish within ${TimeoutSec}s"
    }
    $watch.Stop()
    if ($p.ExitCode -ne 0) {
        throw "$Script failed with exit code $($p.ExitCode):`n$($out.Result)$($err.Result)"
    }
    return $watch.Elapsed.TotalSeconds
}

# Quartiles and median, interpolating linearly between samples.
function Get-Spread {
    param([double[]]$Times)
    $sorted = @($Times | Sort-Object)
    $at = {
        param([double]$p)
        $h = ($sorted.Count - 1) * $p
        $i = [int][math]::Floor($h)
        $j = [math]::Min($i + 1, $sorted.Count - 1)
        $sorted[$i] + ($h - $i) * ($sorted[$j] - $sorted[$i])
    }
    return @{ q1 = & $at 0.25; median = & $at 0.5; q3 = & $at 0.75 }
}

$row = "{0,-12} {1,11} {2,7} {3,11} {4,7} {5,9} {6}"
Write-Host "`n== Rhodesia VM vs Python (median of $Runs runs, seconds; lower is better)" -ForegroundColor Cyan
Write-Host ($row -f "case", "rhodesia_vm", "iqr", "python", "iqr", "abs_diff", "winner")
Write-Host ($row -f "----", "-----------", "---", "------", "---", "--------", "------")

foreach ($rho in Get-ChildItem (Join-Path $Root "bench") -Filter *.rho | Sort-Object Name) {
    $name = $rho.BaseName
    $dir = $rho.DirectoryName
    $py = Join-Path $dir "$name.py"
    if (-not (Test-Path $py)) { continue }

    # Alternated, so a change in machine load reaches both sides
    $vmTimes = @(); $pyTimes = @()
    for ($r = 0; $r -lt $Runs; $r++) {
        $vmTimes += Measure-Run -Exe $Binary -Script $rho.Name -WorkDir $dir
        $pyTimes += Measure-Run -Exe $Python -Script $py -WorkDir $dir
    }
    $vm = Get-Spread $vmTimes
    $cp = Get-Spread $pyTimes

    if ($vm.q1 -le $cp.q3 -and $cp.q1 -le $vm.q3) { $winner = "tie" }
    elseif ($vm.median -lt $cp.median) { $winner = "Rhodesia VM" }
    else { $winner = "Python" }

    Write-Host ($row -f $name, $vm.median.ToString("N3"), ($vm.q3 - $vm.q1).ToString("N3"),
        $cp.median.ToString("N3"), ($cp.q3 - $cp.q1).ToString("N3"),
        [math]::Abs($vm.median - $cp.median).ToString("N3"), $winner)
}

Write-Host "`nOK" -ForegroundColor Green
