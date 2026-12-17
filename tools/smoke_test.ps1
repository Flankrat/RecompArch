# Checks a short scripted play of Black Knight's first mission end to end and exits with 1 if
# anything looks wrong. A run passes when the log has no error lines, sound and Wii Remote 1
# came up, the HOME menu's linked module matched the recompiled image, the frame rate held in
# the second half, the screenshots are there and not blank, and play reached a stage.
#   powershell -ExecutionPolicy Bypass -File tools/smoke_test.ps1 [-Fps60] [-Exe path] [-Data dir] [-Nand dir]
# Without -Exe it plays the one-game build out/RecompArch.exe with the game installed in game/.
# For a multi-game hub build, -Exe names the hub's RecompArch.exe, -Data the game's data folder
# (passed on as --data) and -Nand a save folder (passed on as --nand). Every run is muted.
#
# HOME menu check: no runtime prints a line when the HOME menu opens. What the runtime does
# print is the hash check of the release's linked module (runtime/cpu/cpu.cpp RsoVerified),
# which for Black Knight is the HOME menu .rso: the game links it while booting (about 20 s in,
# long before the script presses HOME) and, when its bytes match the image the build recompiled,
# the log says "linked module at <address> is the image this build recompiled". So the check
# proves the HOME menu's code is the recompiled one; it does not prove the menu opened.
#
# Stage check: the log, telemetry and probes say nothing about stages in a run like this one
# (telemetry and probes are only sampled in --tas runs, and the input script used here is not
# one), so the check looks at the screenshots. From about 66 s on the input script keeps Sonic
# running forward and slashing, so in a stage the camera moves and two screenshots taken 20 s
# apart show different pictures. A game left on the title screen (or stuck in any menu) shows
# almost the same picture in every shot, so the last shots hardly differ and the check fails.
param(
    [switch]$Fps60,
    [string]$Exe = "",    # the program to start (default: out\RecompArch.exe)
    [string]$Data = "",   # a hub build: the game's data folder (--data)
    [string]$Nand = ""    # a hub build: the save folder to use (--nand)
)
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "out\RecompArch.exe" }
$Exe = [IO.Path]::GetFullPath($Exe)
# the log and the shot_* pictures are written next to the program
$out = Split-Path -Parent $Exe

$script = Join-Path $PSScriptRoot "scripts\bk_smoke.txt"
if (-not (Test-Path $script)) { throw "input script not found: $script" }
if ($Data -and -not (Test-Path $Data)) { throw "data folder not found: $Data" }
if ($Nand -and -not (Test-Path $Nand)) { throw "save folder not found: $Nand" }

# a screenshot every N frames from frame N on; twice the frames at 60 fps for the same moments
$n = if ($Fps60) { 1200 } else { 600 }
$gameArgs = "--nobox --skip-launcher --mute"
if ($Data) { $gameArgs += " --data `"$([IO.Path]::GetFullPath($Data))`"" }
if ($Nand) { $gameArgs += " --nand `"$([IO.Path]::GetFullPath($Nand))`"" }
if ($Fps60) { $gameArgs += " --60fps" }
$gameArgs += " --input-script `"$script`" --shots $n --shots-start $n"
& (Join-Path $PSScriptRoot "run_test.ps1") -Seconds 200 -GameArgs $gameArgs -Exe $Exe | Out-Null
Start-Sleep -Seconds 2

$failures = @()
$log = @(Get-Content (Join-Path $out "RecompArch.log") -ErrorAction SilentlyContinue)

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

# Reads one screenshot on a coarse grid (every 37th pixel both ways) as a list of R, G, B values
function Read-ShotGrid([string]$path) {
    $bmp = New-Object System.Drawing.Bitmap $path
    try {
        $values = New-Object System.Collections.Generic.List[int]
        $cols = @(0..[Math]::Floor(($bmp.Width - 1) / 37) | ForEach-Object { $_ * 37 })
        $rows = @(0..[Math]::Floor(($bmp.Height - 1) / 37) | ForEach-Object { $_ * 37 })
        foreach ($row in $rows) {
            foreach ($col in $cols) {
                $c = $bmp.GetPixel($col, $row)
                $values.AddRange([int[]]@($c.R, $c.G, $c.B))
            }
        }
        return ,$values
    } finally {
        $bmp.Dispose()
    }
}

# the screenshots: enough of them, and the last few not blank
Add-Type -AssemblyName System.Drawing
$shots = @(Get-ChildItem (Join-Path $out "shot_*.bmp") -ErrorAction SilentlyContinue | Sort-Object Name)
if ($shots.Count -lt 5) {
    $failures += "only $($shots.Count) screenshot(s), at least 5 expected"
}
$grids = @()
foreach ($shot in ($shots | Select-Object -Last 3)) {
    $grid = Read-ShotGrid $shot.FullName
    $grids += ,$grid
    $sum = 0
    foreach ($v in $grid) { $sum += $v }
    if ($sum -lt 1000) { $failures += "screenshot $($shot.Name) is blank" }
}

# a stage was reached: each of the last shots differs clearly from the one before it (mean
# difference per colour channel on the grid, 0-255; a moving camera gives far more than this,
# a still menu far less)
$minChange = 10
$changes = @()
for ($i = 1; $i -lt $grids.Count; $i++) {
    $a = $grids[$i - 1]; $b = $grids[$i]
    $count = [Math]::Min($a.Count, $b.Count)
    $diff = 0
    for ($k = 0; $k -lt $count; $k++) { $diff += [Math]::Abs($a[$k] - $b[$k]) }
    $changes += $(if ($count -gt 0) { $diff / $count } else { 0 })
}
if ($grids.Count -lt 3) {
    $failures += "too few screenshots to tell whether play reached a stage"
} elseif (@($changes | Where-Object { $_ -lt $minChange }).Count -gt 0) {
    $shown = ($changes | ForEach-Object { [Math]::Round($_, 1) }) -join ", "
    $failures += "play never seems to reach a stage: the last screenshots barely change (mean change $shown, at least $minChange expected)"
}

if ($failures.Count -gt 0) {
    Write-Host "SMOKE TEST FAILED:"
    foreach ($f in $failures) { Write-Host "    $f" }
    exit 1
}
$lowest = if ($kept.Count -gt 0) { ($kept | Measure-Object -Minimum).Minimum } else { 0 }
$moved = ($changes | ForEach-Object { [Math]::Round($_, 1) }) -join ", "
Write-Host ("SMOKE TEST PASSED: {0} screenshots, lowest frame rate {1} fps, last shots changed by {2}" -f $shots.Count, [Math]::Round($lowest, 1), $moved)
