# SPDX-License-Identifier: GPL-2.0-or-later
# Checks a short scripted play of Black Knight's first mission end to end and exits with 1 if
# anything looks wrong.
#   powershell -ExecutionPolicy Bypass -File tools/smoke_test.ps1 [-Fps60] [-Exe path] [-Data dir] [-Nand dir]
# Without -Exe it plays the one-game build out/RecompArch.exe with the game installed in game/.
# For a multi-game hub build, -Exe names the hub's RecompArch.exe, -Data the game's data folder
# (passed on as --data) and -Nand a save folder (passed on as --nand; without it each run makes a
# new empty one under smoke\). Every run is muted.
#
# The run: the TAS script tools/tas/bk_smoke.tas (docs/tas.md) plays the game from the logos
# through the title, the name dialog, the ADVENTURE menu and the opening film into the first
# stage, then runs forward, slashes and jumps there, opens and closes the HOME menu once, takes
# pictures on the way and quits by itself. Every step waits until the game has done something
# (read a given disc file, or moved the stage timer) and has its own timeout, so a busy PC makes
# the run slower but does not make it skip a step. The script expects the USA release and a
# save folder with no Black Knight save in it (the first start asks for a name). The older
# fixed-time input script tools/scripts/bk_smoke.txt is no longer used here; it stays for other
# tools.
#
# What each check proves:
# - the run ended by itself with exit code 0 and logged its "smoke: done" marker: every step of
#   the script was met in time. A step that timed out ends the run with exit code 3, and the
#   failure names that step (the "# step:" comment above the line in bk_smoke.tas).
# - stage reached: the stage timer (probe p0, see docs/tas.md) went above zero, then counted to
#   10 seconds, then, after the HOME menu, on to one minute. The timer only counts while a stage
#   is being played, so a game that stays on the title screen, whose attract film keeps the
#   picture moving, cannot pass this.
# - no error lines in the log, and the log says sound and Wii Remote 1 came up.
# - the HOME menu's code is the recompiled one (see the next paragraph).
# - the frame rate held in the second half of the run (the first half is mostly loading).
# - the pictures the script took are there and the last few are not blank. They are not used to
#   judge whether a stage was reached.
#
# HOME menu check: no runtime prints a line when the HOME menu opens. What the runtime does
# print is the hash check of the release's linked module (runtime/cpu/cpu.cpp RsoVerified),
# which for Black Knight is the HOME menu .rso: the game links it while booting (about 20 s in,
# long before the script presses HOME) and, when its bytes match the image the build recompiled,
# the log says "linked module at <address> is the image this build recompiled". So the check
# proves the HOME menu's code is the recompiled one; it does not prove the menu opened.
param(
    [switch]$Fps60,
    [string]$Exe = "",    # the program to start (default: out\RecompArch.exe)
    [string]$Data = "",   # a hub build: the game's data folder (--data)
    [string]$Nand = ""    # the save folder to use (--nand; default: a new empty one under smoke\)
)
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "out\RecompArch.exe" }
$Exe = [IO.Path]::GetFullPath($Exe)
# the log is written next to the program; the script's pictures and telemetry go to smoke\
$out = Split-Path -Parent $Exe
$tasOut = Join-Path $out "smoke"

$script = Join-Path $PSScriptRoot "tas\bk_smoke.tas"
if (-not (Test-Path $script)) { throw "bk_smoke.tas is missing: $script" }
if ($Data -and -not (Test-Path $Data)) { throw "data folder not found: $Data" }
if ($Nand -and -not (Test-Path $Nand)) { throw "save folder not found: $Nand" }
New-Item -ItemType Directory -Force $tasOut | Out-Null
# The script needs a save with no Black Knight save in it. Without -Nand the program would use its
# own save folder, which on a PC that has played the game already holds one, so each run gets a new
# empty folder under smoke\ (named by the start time; old ones are left for the user to clear).
if (-not $Nand) {
    $Nand = Join-Path $tasOut ("save-" + (Get-Date -Format "yyyyMMdd-HHmmss"))
    New-Item -ItemType Directory -Force $Nand | Out-Null
    Write-Host "save folder for this run: $Nand"
}

$gameArgs = "--nobox --skip-launcher --mute"
if ($Data) { $gameArgs += " --data `"$([IO.Path]::GetFullPath($Data))`"" }
if ($Nand) { $gameArgs += " --nand `"$([IO.Path]::GetFullPath($Nand))`"" }
if ($Fps60) { $gameArgs += " --60fps" }
$gameArgs += " --tas `"$script`" --tas-out `"$tasOut`" --telemetry `"$(Join-Path $tasOut 'bk_smoke.csv')`""
# the script quits by itself; this limit only catches a run that hangs
$limit = 600
$start = Get-Date
$outcome = @(& (Join-Path $PSScriptRoot "run_test.ps1") -Seconds $limit -GameArgs $gameArgs -Exe $Exe)
$outcome = if ($outcome.Count -gt 0) { [string]$outcome[-1] } else { "" }
Start-Sleep -Seconds 2

$failures = @()
$log = @(Get-Content (Join-Path $out "RecompArch.log") -ErrorAction SilentlyContinue)
$scriptLines = @(Get-Content $script)

# The step a script line belongs to: the nearest "# step:" comment at or above it
function Get-StepName([int]$lineNo) {
    for ($i = [Math]::Min($lineNo, $scriptLines.Count) - 1; $i -ge 0; $i--) {
        if ($scriptLines[$i] -match '^\s*#\s*step:\s*(.+)$') { return $Matches[1].Trim() }
    }
    return "(no step comment above it)"
}

# how the TAS run ended
$reachedStage = [bool]($log | Where-Object { $_.Contains("TAS: smoke: stage timer running") })
$exitCode = $null
if ($outcome -match 'exited by itself with code (-?\d+)') { $exitCode = [int]$Matches[1] }
if ($null -eq $exitCode) {
    $lastMark = $log | Where-Object { $_.Contains("TAS: smoke: ") } | Select-Object -Last 1
    $lastMark = if ($lastMark) { $lastMark -replace '^.*TAS: smoke: ', '' } else { "none" }
    $failures += "the TAS run did not end by itself within $limit s ($outcome); the last marker it logged: $lastMark"
} elseif ($exitCode -eq 3) {
    $unmet = $log | Where-Object { $_ -match 'TAS: FAIL until at line \d+ still unmet' } | Select-Object -First 1
    if ($unmet -and ($unmet -match 'line (\d+) still unmet after (\S+) s')) {
        $lineNo = [int]$Matches[1]; $waited = $Matches[2]
        $text = if ($lineNo -le $scriptLines.Count) { $scriptLines[$lineNo - 1].Trim() } else { "?" }
        $failures += "TAS step timed out: '$(Get-StepName $lineNo)' (bk_smoke.tas line ${lineNo}: '$text', still false after $waited s)"
    } else {
        $failures += "the TAS run ended with exit code 3 (a step timed out), but the log does not say which"
    }
} elseif ($exitCode -ne 0) {
    $why = $log | Where-Object { $_.StartsWith("[E]") -and $_.Contains("TAS: ") } | Select-Object -First 1
    $failures += "the TAS run ended with exit code $exitCode" + $(if ($why) { ": $why" } else { "" })
} elseif (-not ($log | Where-Object { $_.Contains("TAS: smoke: done") })) {
    $failures += "the TAS run ended with exit code 0 but never logged 'smoke: done' (the script did not play to its end)"
}
if (-not $reachedStage) {
    $failures += "play never reached a stage: the stage timer never started"
}
$checkFails = @($log | Where-Object { $_.Contains("TAS: FAIL check") })
if ($checkFails.Count -gt 0) {
    $failures += "$($checkFails.Count) TAS check(s) failed, the first: $($checkFails[0])"
}

$errors = @($log | Where-Object { $_.StartsWith("[E]") })
if ($errors.Count -gt 0) {
    $failures += "$($errors.Count) error line(s) in the log, the first: $($errors[0])"
}

# what the runtime logs once each part is working (the last one: the HOME menu module, see above)
foreach ($want in "XAudio2 output is up", "WPAD: remote 1 connected", "is the image this build recompiled") {
    if (-not ($log | Where-Object { $_.Contains($want) })) {
        $failures += "the log never says '$want'"
    }
}

# judge only the later half, because the early part is loading
$rates = @()
foreach ($line in $log) {
    foreach ($m in [regex]::Matches($line, 'status: ([0-9.]+) fps')) {
        $v = 0.0
        if ([double]::TryParse($m.Groups[1].Value, [Globalization.NumberStyles]::Float,
                               [Globalization.CultureInfo]::InvariantCulture, [ref]$v)) {
            $rates += $v
        }
    }
}
$kept = @()
if ($rates.Count -gt 0) {
    $half = [int]($rates.Count / 2)
    $kept = @($rates | Select-Object -Last $half)
}
$target = if ($Fps60) { 55 } else { 28 }
$slow = @($kept | Where-Object { $_ -lt $target })
if ($slow.Count -gt 2) {
    $failures += "frame rate below $target fps $($slow.Count) times in the second half"
}

# Adds up one screenshot's R, G and B values on a coarse grid (every 37th pixel both ways)
function Get-ShotGridSum([string]$path) {
    $bmp = New-Object System.Drawing.Bitmap $path
    try {
        $sum = 0
        for ($row = 0; $row -lt $bmp.Height; $row += 37) {
            for ($col = 0; $col -lt $bmp.Width; $col += 37) {
                $c = $bmp.GetPixel($col, $row)
                $sum += [int]$c.R + [int]$c.G + [int]$c.B
            }
        }
        return $sum
    } finally {
        $bmp.Dispose()
    }
}

# the pictures this run's script took (their names sort in the order they were taken): enough
# of them, and the last few not blank
Add-Type -AssemblyName System.Drawing
$shots = @(Get-ChildItem (Join-Path $tasOut "shots\smoke_*.bmp") -ErrorAction SilentlyContinue |
           Where-Object { $_.LastWriteTime -ge $start } | Sort-Object Name)
if ($shots.Count -lt 5) {
    $failures += "only $($shots.Count) screenshot(s) from this run, at least 5 expected"
}
foreach ($shot in ($shots | Select-Object -Last 3)) {
    if ((Get-ShotGridSum $shot.FullName) -lt 1000) { $failures += "screenshot $($shot.Name) is blank" }
}

if ($failures.Count -gt 0) {
    Write-Host "SMOKE TEST FAILED:"
    foreach ($f in $failures) { Write-Host "    $f" }
    exit 1
}
$lowest = if ($kept.Count -gt 0) { ($kept | Measure-Object -Minimum).Minimum } else { 0 }
Write-Host ("SMOKE TEST PASSED: every TAS step met in time, the stage timer passed one minute, {0} screenshots, lowest frame rate {1} fps" -f $shots.Count, [Math]::Round($lowest, 1))
