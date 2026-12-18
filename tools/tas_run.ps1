# SPDX-License-Identifier: GPL-2.0-or-later
# Plays one scripted-input file (docs/tas.md) against a private throwaway duplicate of a test save, so runs never change each other's saves.
#   powershell -ExecutionPolicy Bypass -File tools/tas_run.ps1 -Script tools/tas/x.tas [-Fps60] [-Save base|full|none] [-Full] [-Scale N]
# Collects into out/tas: the run's log (<tag>.log), its telemetry (<tag>.csv) and the
# screenshots the script took (shots/<tag>/). Prints "<tag> : OK", "<tag> : TIMEOUT" or
# "<tag> : FAILED (exit N)", then the first failure lines of the log.
param(
    [Parameter(Mandatory = $true)][string]$Script,   # the .tas file to play
    [switch]$Fps60,                                   # run the game at 60 fps
    [string]$Save = "base",                           # test save folder in out/tasnand; none: an empty one
    [string]$Region = "",                             # release folder game/<Region> to play
    [string]$Tag = "",                                # name of this run's files (default: script name and rate)
    [int]$Seconds = 600,                              # time limit
    [switch]$Full,                                    # the player's real settings: sound, full size, normal priority
    [int]$Scale = 1,                                  # render scale when not -Full
    [string]$Exe = "",                                # the program (default out\RecompArch.exe)
    [string]$ExtraArgs = ""                           # more options for the game, as given
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "out\RecompArch.exe" }
$Exe = [IO.Path]::GetFullPath($Exe)
$exeDir = Split-Path -Parent $Exe

if (-not $Tag) {
    $Tag = [IO.Path]::GetFileNameWithoutExtension($Script) + $(if ($Fps60) { "_60" } else { "_30" })
}

# every run starts from an untouched copy of the save, so runs don't affect each other
$tasDir = Join-Path $root "out\tas"
New-Item -ItemType Directory -Force $tasDir | Out-Null
$nand = Join-Path $root "out\tasnand\run_$Tag"
if (Test-Path $nand) { Remove-Item $nand -Recurse -Force }
if ($Save -eq "none") {
    New-Item -ItemType Directory -Force $nand | Out-Null
} else {
    $saveSrc = Join-Path $root "out\tasnand\$Save"
    if (-not (Test-Path $saveSrc)) { throw "save folder not found: $saveSrc" }
    Copy-Item $saveSrc $nand -Recurse
}

$csv = Join-Path $tasDir "$Tag.csv"
if (-not (Test-Path $Script)) { throw "No such script: $Script" }
$scriptPath = (Resolve-Path $Script).Path

$gameArgs = "--nobox --skip-launcher --tas `"$scriptPath`" --telemetry `"$csv`" --nand `"$nand`""
if ($Region) {
    $data = Join-Path $root "game\$Region"
    if (-not (Test-Path (Join-Path $data "sys\main.dol"))) { throw "no installed release in $data (sys/main.dol missing)" }
    $gameArgs += " --data `"$data`""
}
if ($Fps60) { $gameArgs += " --60fps" }
# low impact unless -Full, so the PC stays usable while it runs
if (-not $Full) { $gameArgs += " --mute --scale $Scale" }
if ($ExtraArgs) { $gameArgs += " $ExtraArgs" }

# only copies started from this very exe: other builds elsewhere keep running
function Stop-ThisExe {
    Get-Process -Name "RecompArch*" -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $Exe } |
        Stop-Process -Force -ErrorAction SilentlyContinue
}

Stop-ThisExe
$start = Get-Date
$proc = Start-Process -FilePath $Exe -ArgumentList $gameArgs -WorkingDirectory $exeDir -WindowStyle Minimized -PassThru
$null = $proc.Handle   # (kept open, or ExitCode reads empty once it has ended)
if (-not $Full) {
    try { $proc.PriorityClass = 'BelowNormal' } catch { }
}
$exitCode = $null
if ($proc.WaitForExit($Seconds * 1000)) {
    $exitCode = $proc.ExitCode
} else {
    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
}
Stop-ThisExe
Start-Sleep -Milliseconds 300

$logCopy = Join-Path $tasDir "$Tag.log"
$gameLog = Join-Path $exeDir "RecompArch.log"
if (Test-Path $gameLog) { Copy-Item $gameLog $logCopy -Force }

# shot names repeat between frame rates, so each run keeps its own
$shotSrc = Join-Path $exeDir "shots"
if (Test-Path $shotSrc) {
    $newShots = @(Get-ChildItem $shotSrc -Filter *.bmp | Where-Object { $_.LastWriteTime -ge $start })
    if ($newShots.Count -gt 0) {
        $shotDst = Join-Path $tasDir "shots\$Tag"
        New-Item -ItemType Directory -Force $shotDst | Out-Null
        $newShots | Move-Item -Destination $shotDst -Force
    }
}

$fails = @()
if (Test-Path $logCopy) {
    $fails = @(Select-String -Path $logCopy -Pattern 'TAS: FAIL', '[E]' -SimpleMatch | ForEach-Object { $_.Line })
}
if ($null -eq $exitCode) { $result = "TIMEOUT" }
elseif ($exitCode -eq 0 -and $fails.Count -eq 0) { $result = "OK" }
else { $result = "FAILED (exit $exitCode)" }
"$Tag : $result"
$fails | Select-Object -First 5
