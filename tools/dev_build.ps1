# SPDX-License-Identifier: GPL-2.0-or-later
# One-step Windows build through the windows-clang preset from an ordinary PowerShell window: when no
# Visual Studio developer environment is active it sets one up first (vswhere, Enter-VsDevShell),
# fetches the pinned LLVM (tools\fetch_toolchain.py --developer) if it isn't there yet,
# configures once if build\windows-clang has no cache yet, then builds. The calling shell's
# folder and environment are left as they were.
#   powershell -ExecutionPolicy Bypass -File tools/dev_build.ps1      (or pwsh, from any folder)
# The configure and build output goes to out\configure.log and out\build.log.
# Exit codes: 0 the build succeeded (prints BUILD OK); 1 no Visual Studio found, configure
# failed or the build failed (prints BUILD FAILED for the last).
$ErrorActionPreference = 'Stop'

# the caller's environment, put back exactly on the way out
$savedEnv = @{}
foreach ($v in Get-ChildItem env:) { $savedEnv[$v.Name] = $v.Value }
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    if (-not $env:VSCMD_VER) {
        $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
        if (-not (Test-Path $vswhere)) {
            $onPath = Get-Command vswhere.exe -ErrorAction SilentlyContinue
            $vswhere = if ($onPath) { $onPath.Source } else { $null }
        }
        $vs = $null
        if ($vswhere) {
            $vs = & $vswhere -latest -products * -version 17.0 `
                -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
                Select-Object -First 1
        }
        if (-not $vs) {
            Write-Host "No Visual Studio (17.0+) with the C++ x64/x86 build tools was found."
            exit 1
        }
        # on PATH because Visual Studio's setup scripts look it up by name
        $env:PATH = "$(Split-Path -Parent $vswhere);$env:PATH"
        Import-Module (Join-Path $vs "Common7\Tools\Microsoft.VisualStudio.DevShell.dll")
        Enter-VsDevShell -VsInstallPath $vs -SkipAutomaticLocation `
            -DevCmdArguments "-arch=amd64 -host_arch=amd64 -no_logo" | Out-Null
    }

    # the CMake and Ninja that come with Visual Studio win over older standalone copies
    $vsCMake = $null
    if ($env:VSINSTALLDIR) {
        $vsCMake = Join-Path $env:VSINSTALLDIR "Common7\IDE\CommonExtensions\Microsoft\CMake"
    }
    if ($vsCMake) {
        $env:PATH = "$vsCMake\CMake\bin;$vsCMake\Ninja;$env:PATH"
    }
    # the preset's compiler: the LLVM release pinned in tools\fetch_toolchain.py, fetched once
    # into the toolchain cache (needs Python 3.14+ as py -3; quick when it is already there)
    & py -3 (Join-Path $root "tools\fetch_toolchain.py") --developer
    if ($LASTEXITCODE -ne 0) {
        Write-Host "Fetching the pinned LLVM failed (py -3 tools\fetch_toolchain.py --developer)."
        exit 1
    }

    New-Item -ItemType Directory -Force (Join-Path $root "out") | Out-Null
    $configureLog = Join-Path $root "out\configure.log"
    $buildLog = Join-Path $root "out\build.log"

    # through cmd: PowerShell 5.1's redirection writes UTF-16 and turns stderr lines into errors
    # (again when the folder was set up before the preset used the pinned LLVM: the configure
    # then says to move the old folder away)
    $cache = Join-Path $root "build\windows-clang\CMakeCache.txt"
    if (-not (Test-Path $cache) -or -not (Select-String -Path $cache -Pattern '^RECOMP_REQUIRE_PINNED_LLVM' -Quiet)) {
        cmd /c "cmake --preset windows-clang > `"$configureLog`" 2>&1"
        if ($LASTEXITCODE -ne 0) {
            Get-Content $configureLog | Write-Host
            Write-Host "CONFIGURE FAILED (see out\configure.log)"
            exit 1
        }
    }

    cmd /c "cmake --build --preset windows-clang > `"$buildLog`" 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Select-String -Path $buildLog -Pattern 'error', 'FAILED' -SimpleMatch -CaseSensitive |
            ForEach-Object { Write-Host $_.Line }
        Write-Host "BUILD FAILED"
        exit 1
    }
    Write-Host "BUILD OK"
    exit 0
}
finally {
    Pop-Location
    # drop what the run added, put back what it changed
    foreach ($v in Get-ChildItem env:) {
        if (-not $savedEnv.ContainsKey($v.Name)) {
            Remove-Item -LiteralPath "env:$($v.Name)" -ErrorAction SilentlyContinue
        }
    }
    foreach ($name in $savedEnv.Keys) {
        if ([Environment]::GetEnvironmentVariable($name) -cne $savedEnv[$name]) {
            Set-Item -LiteralPath "env:$name" -Value $savedEnv[$name]
        }
    }
}
