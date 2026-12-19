# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
    Checks what the program decides at start-up from its command line and environment (B6 gate).

.DESCRIPTION
    Starts the program three times as a hidden run on an installed game with the test aid
    RECOMP_START_STATE=<file>: the game thread writes the start-up state to <file> right after the
    watch-address step and the program quits (exit code 0), before the game runs. Checks:
      1. --log <file> --watch 0, RECOMP_DSP_LLE=1x: the log file is <file>; --watch 0 sets no
         watch; DSP LLE is on (only the first character of the variable counts); the EFB clear
         byte is the game's Dolphin value or 0 when it has none (-EfbClearByte); audio muted.
      2. --log --watch 8000abcd, RECOMP_DSP_LLE=0: the value after --log is the log file's name
         even when it looks like a flag, so --watch is not read from it (no watch); DSP LLE off.
      3. --watch 8000ABCD, RECOMP_DSP_LLE=2: the watch is set to 8000abcd (so 1 and 2 are not
         passing by accident); DSP LLE off (only a first character 1 turns it on).
    Every run gets its own NAND folder under -Work, so the game's folders are not written.
    Exit code 0 when every check passed, 1 otherwise; each check prints PASS/FAIL.

.PARAMETER Exe          The program (RecompArch.exe of the build to check). Required.
.PARAMETER Data         An installed game's data folder (e.g. ...\games\Melee\game\GALE01). Required.
.PARAMETER Work         A scratch folder (created; files of earlier runs are overwritten). Required.
.PARAMETER EfbClearByte The game's expected EFB clear byte (default 0: no Dolphin value).
.PARAMETER TimeoutSec   Time limit per run (default 120).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\start_state_test.ps1 -Exe out\RecompArch.exe -Data D:\hub\games\Melee\game\GALE01 -Work $env:TEMP\start_state
#>
param(
    [string]$Exe,
    [string]$Data,
    [string]$Work,
    [int]$EfbClearByte = 0,
    [int]$TimeoutSec = 120,
    [switch]$Help
)
if ($Help -or -not $Exe -or $Exe -in @("--help", "-h", "/?") -or -not $Data -or -not $Work) {
    Get-Help $PSCommandPath -Detailed
    exit 0
}
$ErrorActionPreference = "Stop"
$Exe = (Resolve-Path $Exe).Path
New-Item -ItemType Directory -Force -Path $Work | Out-Null
$Work = (Resolve-Path $Work).Path
$script:failed = 0

# Prints one check's result to the host, not the output stream: Invoke-StartRun calls this before
# it returns its hashtable, and anything written to the output stream there would become part of
# its return value (an array), so the caller's $s["key"] lookups would all come back empty.
function Test-Check([string]$name, [bool]$ok, [string]$detail) {
    if ($ok) { Write-Host "PASS $name" } else { Write-Host "FAIL $name ($detail)"; $script:failed++ }
}

# One run: returns the state file as a hashtable (empty when the run failed)
function Invoke-StartRun([string]$name, [string[]]$flags, [string]$dspLle) {
    $state = Join-Path $Work "$name.state.txt"
    $nand = Join-Path $Work "$name.nand"
    Remove-Item $state -ErrorAction SilentlyContinue
    New-Item -ItemType Directory -Force -Path $nand | Out-Null
    $env:RECOMP_START_STATE = $state
    if ($dspLle) { $env:RECOMP_DSP_LLE = $dspLle } else { Remove-Item Env:RECOMP_DSP_LLE -ErrorAction SilentlyContinue }
    $argList = @("--skip-launcher", "--hidden", "--nobox", "--data", "`"$Data`"", "--nand", "`"$nand`"") + $flags
    try {
        $p = Start-Process -FilePath $Exe -ArgumentList $argList -WorkingDirectory $Work -WindowStyle Minimized -PassThru
        if (-not $p.WaitForExit($TimeoutSec * 1000)) {
            $p.Kill()
            Test-Check "$name ends by itself" $false "still running after $TimeoutSec s"
            return @{}
        }
        Test-Check "$name exit code 0" ($p.ExitCode -eq 0) "exit code $($p.ExitCode)"
    } finally {
        Remove-Item Env:RECOMP_START_STATE -ErrorAction SilentlyContinue
        Remove-Item Env:RECOMP_DSP_LLE -ErrorAction SilentlyContinue
    }
    $s = @{}
    if (-not (Test-Path $state)) { Test-Check "$name wrote the state file" $false $state; return $s }
    foreach ($line in Get-Content $state) {
        $eq = $line.IndexOf("=")
        if ($eq -gt 0) { $s[$line.Substring(0, $eq)] = $line.Substring($eq + 1) }
    }
    $keys = @("game", "log", "mute", "frame_rate", "watch", "dsp_lle", "efb_clear_byte")
    $missing = @($keys | Where-Object { -not $s.ContainsKey($_) })
    Test-Check "$name state file has every key" ($missing.Count -eq 0) ("missing: " + ($missing -join ", "))
    return $s
}

# 1. --log <file>, --watch 0, RECOMP_DSP_LLE=1x
$log1 = Join-Path $Work "run1.log"
$s = Invoke-StartRun "run1" @("--log", "`"$log1`"", "--watch", "0") "1x"
Test-Check "run1 log file is the --log value" ($s["log"] -eq $log1) "log=$($s['log'])"
Test-Check "run1 --watch 0 sets no watch" ($s["watch"] -eq "none") "watch=$($s['watch'])"
Test-Check "run1 RECOMP_DSP_LLE=1x turns DSP LLE on" ($s["dsp_lle"] -eq "1") "dsp_lle=$($s['dsp_lle'])"
Test-Check "run1 EFB clear byte" ($s["efb_clear_byte"] -eq "$EfbClearByte") "efb_clear_byte=$($s['efb_clear_byte'])"
Test-Check "run1 hidden run is muted" ($s["mute"] -eq "1") "mute=$($s['mute'])"

# 2. the value after --log is never read as a flag
$s = Invoke-StartRun "run2" @("--log", "--watch", "8000abcd") "0"
Test-Check "run2 log file is named --watch" ($s["log"] -eq "--watch") "log=$($s['log'])"
Test-Check "run2 --watch inside --log's value sets no watch" ($s["watch"] -eq "none") "watch=$($s['watch'])"
Test-Check "run2 RECOMP_DSP_LLE=0 turns DSP LLE off" ($s["dsp_lle"] -eq "0") "dsp_lle=$($s['dsp_lle'])"

# 3. a real watch address (hex, any case)
$s = Invoke-StartRun "run3" @("--watch", "8000ABCD") "2"
Test-Check "run3 --watch 8000ABCD sets the watch" ($s["watch"] -eq "8000abcd") "watch=$($s['watch'])"
Test-Check "run3 RECOMP_DSP_LLE=2 leaves DSP LLE off (only 1 turns it on)" ($s["dsp_lle"] -eq "0") "dsp_lle=$($s['dsp_lle'])"

if ($script:failed) { Write-Output "$($script:failed) FAILED"; exit 1 }
Write-Output "ALL PASSED"
exit 0
