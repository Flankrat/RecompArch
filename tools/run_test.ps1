# SPDX-License-Identifier: GPL-3.0-or-later
# Starts the program for a timed test run and stops it afterwards: copies of this exe still
# running are stopped first and the shot_* files next to it are cleared, then it runs minimized
# for up to -Seconds. Prints the CPU time it used when it had to be stopped, or its exit code
# when it ended by itself.
#   powershell -ExecutionPolicy Bypass -File tools/run_test.ps1 [-Seconds 30] [-GameArgs "..."] [-Exe path]
param([int]$Seconds = 30, [string]$GameArgs = "--nobox --skip-launcher", [string]$Exe = "")
$root = Split-Path -Parent $PSScriptRoot
if (-not $Exe) { $Exe = Join-Path $root "out\RecompArch.exe" }
$Exe = [IO.Path]::GetFullPath($Exe)
$exeDir = Split-Path -Parent $Exe

# only copies started from this very exe: other builds elsewhere keep running
function Stop-ThisExe {
    Get-Process -Name "RecompArch*" -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $Exe } |
        Stop-Process -Force -ErrorAction SilentlyContinue
}

Stop-ThisExe
Remove-Item (Join-Path $exeDir "shot_*") -Force -ErrorAction SilentlyContinue

$proc = Start-Process -FilePath $Exe -ArgumentList $GameArgs -WorkingDirectory $exeDir -WindowStyle Minimized -PassThru
$null = $proc.Handle   # (kept open, or ExitCode reads empty once it has ended)
if (-not $proc.WaitForExit($Seconds * 1000)) {
    $proc.Refresh()
    $cpu = $proc.TotalProcessorTime.TotalSeconds
    Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
    "still running after $Seconds s, stopped (CPU time {0:F1} s)" -f $cpu
} else {
    "exited by itself with code $($proc.ExitCode)"
}
Stop-ThisExe
