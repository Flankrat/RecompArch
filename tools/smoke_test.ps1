# Plays the first mission with a recorded input script and checks that the game really ran:
# no error lines in the log, sound, the Wii Remote and the HOME menu came up, the frame rate
# held, and the screenshots it took are not blank.
#   powershell -ExecutionPolicy Bypass -File tools/smoke_test.ps1 [-Fps60]
# Requires: an installed game in game/ + a built out/RecompArch.exe. Exit code 1 when a
# check failed.
param([switch]$Fps60)
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root "out"

$script = Join-Path $PSScriptRoot "scripts\mission1.txt"
if (-not (Test-Path $script)) { throw "input script not found: $script" }

# a screenshot every N frames from frame N on; twice the frames at 60 fps for the same moments
$n = if ($Fps60) { 1200 } else { 600 }
$gameArgs = "--nobox --skip-launcher"
if ($Fps60) { $gameArgs += " --60fps" }
$gameArgs += " --input-script `"$script`" --shots $n --shots-start $n"
& (Join-Path $PSScriptRoot "run_test.ps1") -Seconds 200 -GameArgs $gameArgs | Out-Null
Start-Sleep -Seconds 2

$failures = @()
$log = @(Get-Content (Join-Path $out "RecompArch.log") -ErrorAction SilentlyContinue)

$errors = @($log | Where-Object { $_.StartsWith("[E]") })
if ($errors.Count -gt 0) {
    $failures += "$($errors.Count) error line(s) in the log, the first: $($errors[0])"
}

# what the runtime logs once each part is working
foreach ($want in "XAudio2 output is up", "WPAD: remote 1 connected", "HOME menu module") {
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

# the screenshots: enough of them, and the last few not blank
Add-Type -AssemblyName System.Drawing
$shots = @(Get-ChildItem (Join-Path $out "shot_*.bmp") -ErrorAction SilentlyContinue)
if ($shots.Count -lt 5) {
    $failures += "only $($shots.Count) screenshot(s), at least 5 expected"
}
foreach ($shot in ($shots | Select-Object -Last 3)) {
    $bmp = New-Object System.Drawing.Bitmap $shot.FullName
    try {
        $sum = 0
        for ($y = 0; $y -lt $bmp.Height; $y += 37) {
            for ($x = 0; $x -lt $bmp.Width; $x += 37) {
                $p = $bmp.GetPixel($x, $y)
                $sum += $p.R + $p.G + $p.B
            }
        }
    } finally {
        $bmp.Dispose()
    }
    if ($sum -lt 1000) { $failures += "screenshot $($shot.Name) is blank" }
}

if ($failures.Count -gt 0) {
    Write-Host "SMOKE TEST FAILED:"
    foreach ($f in $failures) { Write-Host "    $f" }
    exit 1
}
$lowest = if ($kept.Count -gt 0) { ($kept | Measure-Object -Minimum).Minimum } else { 0 }
Write-Host ("SMOKE TEST PASSED: {0} screenshots, lowest frame rate {1} fps" -f $shots.Count, [Math]::Round($lowest, 1))
