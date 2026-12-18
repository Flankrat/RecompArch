# SPDX-License-Identifier: GPL-2.0-or-later
# Plays the tools/tas/missions/<Filter>.tas scripts in turn through tools/tas_run.ps1 on the "full" save.
# Every script is played once per rate given in -Rates (30 and 60 fps unless told otherwise).
#   powershell -ExecutionPolicy Bypass -File tools/tas_batch.ps1 [-Filter name*] [-Rates 30,60] [-Resume] [-Full]
# Results: each run's log and telemetry under out/tas, and the game's call counts per script and
# rate in out/dumps/<script>_<rate>.calls. The call counts need the game's code library built
# with counting on first:
#   py tools/build_game_dll.py --game <game> --out out/game_code/<game>.dll --call-counts
# and built again without --call-counts afterwards to play normally.
# -Resume skips a script and rate whose .calls file is already there (to continue a batch that
# was stopped). -Full runs with the real settings (tas_run.ps1 -Full), tagged <script>_<rate>_full.
param([string]$Filter = "*", [string]$Exe = "", [switch]$Resume, [switch]$Full, [int[]]$Rates = @(30, 60))
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "out\RecompArch.exe" }

# two batches at once would stop each other's game (tas_run stops running copies first)
$others = @(Get-CimInstance Win32_Process -Filter "Name = 'powershell.exe'" |
    Where-Object { $_.ProcessId -ne $PID -and $_.CommandLine -like "*tas_batch.ps1*" })
if ($others.Count -gt 0) {
    throw "another tas_batch.ps1 is already running (process $(($others | ForEach-Object { $_.ProcessId }) -join ', '))"
}

# git keeps no empty folder, so tas/missions may be missing altogether: nothing to play is a
# warning, not a failure
$missions = Join-Path $PSScriptRoot "tas\missions"
$scripts = @()
if (Test-Path $missions -PathType Container) {
    $scripts = @(Get-ChildItem $missions -Filter "$Filter.tas" | Sort-Object Name)
}
if ($scripts.Count -eq 0) {
    Write-Warning "no mission scripts to run: nothing matches $Filter.tas in $missions"
    exit 0
}

$dumps = Join-Path $root "out\dumps"
$tasRun = Join-Path $PSScriptRoot "tas_run.ps1"
foreach ($tas in $scripts) {
    $name = $tas.BaseName
    foreach ($rate in $Rates) {
        $calls = Join-Path $dumps "$($name)_$rate.calls"
        if ($Resume -and (Test-Path $calls)) { continue }
        $runArgs = @("-ExecutionPolicy", "Bypass", "-File", $tasRun, "-Script", $tas.FullName, "-Save", "full",
                     "-Exe", $Exe, "-Seconds", "420")
        if ($rate -eq 60) { $runArgs += "-Fps60" }
        if ($Full) { $runArgs += @("-Full", "-Tag", "$($name)_$($rate)_full") }
        $result = & powershell @runArgs
        # the game writes <script>.calls when the script ends: keep one per rate
        $written = Join-Path $dumps "$name.calls"
        if (Test-Path $written) { Move-Item $written $calls -Force }
        "$(Get-Date -Format HH:mm) $(@($result) -join ' ')"
    }
}
