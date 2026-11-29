<#
.SYNOPSIS
    Runs every Full_Framework sample in deterministic capture mode and saves one PNG per sample.

.DESCRIPTION
    Starts _Output/Bin/x64/<Configuration>/<sample>.exe for every Full_Framework project, one at a time, with
    --capture <OutDir>/<name>.png --capture-frame <Frame>, working directory = the exe's directory.
    Exit code: 0 if every sample produced a PNG, 1 otherwise.

.EXAMPLE
    .\Tools\CaptureSamples.ps1 -Configuration Debug -OutDir _Output\Captures\FXC_Debug
    .\Tools\CaptureSamples.ps1 -Configuration Release -OutDir _Output\Captures\X -Only '08_*'
#>
param(
    [Parameter(Mandatory = $true)][ValidateSet('Debug', 'Release')][string]$Configuration,
    [Parameter(Mandatory = $true)][string]$OutDir,
    [int]$Frame = 40,
    [string]$Only = '*',
    [int]$TimeoutSeconds = 120
)

$ErrorActionPreference = 'Stop'

$repo   = Split-Path -Parent $PSScriptRoot
$binDir = Join-Path $repo "_Output\Bin\x64\$Configuration"
if (-not (Test-Path -LiteralPath $binDir)) { throw "Build output not found: $binDir" }

# Relative paths are taken relative to the caller's directory (as .NET would NOT do reliably).
if (-not [System.IO.Path]::IsPathRooted($OutDir)) { $OutDir = Join-Path (Get-Location).Path $OutDir }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# The projects name the samples, so an old .exe left in the output folder is never picked up.
$exes = foreach ($project in Get-ChildItem -Path (Join-Path $repo 'Samples\Full_Framework\*\*.vcxproj')) {
    $xml  = [xml](Get-Content -LiteralPath $project.FullName -Raw)
    $name = ($xml.Project.PropertyGroup | Where-Object { $_.ProjectName } | Select-Object -First 1).ProjectName
    if (-not $name) { $name = $project.BaseName }
    if ($name -notlike $Only) { continue }
    $exe = Join-Path $binDir "$name.exe"
    if (-not (Test-Path -LiteralPath $exe)) { throw "Not built: $exe" }
    Get-Item -LiteralPath $exe
}
$exes = @($exes | Sort-Object Name)

if (-not $exes) { Write-Host "No samples matched in $binDir (Only='$Only')."; exit 1 }

$failed = 0
foreach ($exe in $exes) {
    $name = $exe.BaseName
    $png  = Join-Path $OutDir "$name.png"
    $log  = Join-Path $OutDir "$name.log"
    $err  = Join-Path $OutDir "$name.err.log"
    Remove-Item -LiteralPath $png, $log, $err -ErrorAction SilentlyContinue

    $p = Start-Process -FilePath $exe.FullName -WorkingDirectory $exe.DirectoryName `
        -ArgumentList @('--capture', "`"$png`"", '--capture-frame', $Frame) `
        -RedirectStandardOutput $log -RedirectStandardError $err -PassThru
    # Reading the handle now keeps ExitCode available after the process ends (PS 5.1 quirk).
    $null = $p.Handle

    $timedOut = -not $p.WaitForExit($TimeoutSeconds * 1000)
    if ($timedOut) {
        try { $p.Kill() } catch { }
        $p.WaitForExit()
        $code = 'timeout'
    } else {
        $code = $p.ExitCode
    }

    $ok = (-not $timedOut) -and ($code -eq 0) -and (Test-Path -LiteralPath $png)
    if ($ok) {
        Write-Host ("{0,-44} exit={1,-8} OK" -f $name, $code)
        Remove-Item -LiteralPath $log, $err -ErrorAction SilentlyContinue
    } else {
        $failed++
        Write-Host ("{0,-44} exit={1,-8} FAILED" -f $name, $code) -ForegroundColor Red
        foreach ($f in @($log, $err)) {
            if ((Test-Path -LiteralPath $f) -and (Get-Item -LiteralPath $f).Length -gt 0) {
                Get-Content -LiteralPath $f | Select-Object -First 10 | ForEach-Object { Write-Host "    $_" }
            }
        }
    }
}

Write-Host ""
Write-Host ("{0} of {1} captured to {2}" -f ($exes.Count - $failed), $exes.Count, $OutDir)
if ($failed -gt 0) { exit 1 }
exit 0
