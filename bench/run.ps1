<#
.SYNOPSIS
  Compara Rhodesia VM vs Python en cada caso de banco de pruebas de bench\.

.DESCRIPTION
  Ejecuta cada bench\*.rho que tenga un bench\*.py gemelo en la VM de Rhodesia
  (default, sin --eval) y en Python, mide el mejor de N pasadas y declara el
  ganador (tiempo menor) de cada caso.

.EXAMPLE
  .\bench\run.ps1
  .\bench\run.ps1 -Binary C:\path\rhodesia.exe -Runs 5
#>
[CmdletBinding()]
param(
    [string]$Binary = "",
    [string]$Python = "python",
    [int]$Runs = 3,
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

function Invoke-Rho {
    param([string[]]$ArgList, [string]$WorkDir, [string]$Exe)
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe
    $psi.Arguments = ($ArgList | ForEach-Object { '"' + $_ + '"' }) -join ' '
    $psi.WorkingDirectory = $WorkDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $p = [System.Diagnostics.Process]::Start($psi)
    $p.StandardInput.Close()
    $out = $p.StandardOutput.ReadToEndAsync()
    $err = $p.StandardError.ReadToEndAsync()
    if (-not $p.WaitForExit($TimeoutSec * 1000)) {
        try { $p.Kill() } catch {}
        return "<<timeout after ${TimeoutSec}s>>"
    }
    return (($out.Result + $err.Result) -replace "`r`n", "`n")
}

Write-Host "`n== Rhodesia VM vs Python (best of $Runs, seconds; lower is better)" -ForegroundColor Cyan
Write-Host ("{0,-12} {1,12} {2,12} {3}" -f "case", "rhodesia_vm", "python", "winner")
Write-Host ("{0,-12} {1,12} {2,12} {3}" -f "----", "------------", "------------", "------")

foreach ($rho in Get-ChildItem (Join-Path $Root "bench") -Filter *.rho | Sort-Object Name) {
    $name = $rho.BaseName
    $dir = $rho.DirectoryName
    $py = Join-Path $dir "$name.py"
    if (-not (Test-Path $py)) { continue }

    $tVm = 0; $tPy = 0
    for ($r = 0; $r -lt $Runs; $r++) {
        $t0 = Get-Date
        Invoke-Rho -Exe $Binary -ArgList @($rho.Name) -WorkDir $dir | Out-Null
        $t1 = Get-Date
        $tt = ($t1 - $t0).TotalSeconds
        if ($r -eq 0 -or $tt -lt $tVm) { $tVm = $tt }
    }
    for ($r = 0; $r -lt $Runs; $r++) {
        $t0 = Get-Date
        Invoke-Rho -Exe $Python -ArgList @($py) -WorkDir $dir | Out-Null
        $t1 = Get-Date
        $tt = ($t1 - $t0).TotalSeconds
        if ($r -eq 0 -or $tt -lt $tPy) { $tPy = $tt }
    }

    if ($tVm -lt $tPy) { $winner = "Rhodesia VM" }
    elseif ($tPy -lt $tVm) { $winner = "Python" }
    else { $winner = "tie" }

    Write-Host ("{0,-12} {1,12:N3} {2,12:N3} {3}" -f $name, $tVm, $tPy, $winner)
}

Write-Host "`nOK" -ForegroundColor Green
