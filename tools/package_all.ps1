# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
Builds and packages every game as its own self-contained folder, dist\<program>\, with the
game's own exe at the top.

.DESCRIPTION
Usage (from any PowerShell window; Visual Studio 2022 or newer with the C++ workload):
  powershell -ExecutionPolicy Bypass -File tools\package_all.ps1 [-Games <game>,<game>] [-Help]

  -Games  recipe folder names (e.g. zerogravity,freeriders); default: every game that can be
          built here
  -Help   shows this text

For each recipe (recipes\<console>\<game>\recipe.json):
  GameCube / Wii: needs its recompiled code (generated\<game>\, tools\build_generated.py).
  Xbox 360 / Xbox: needs its program, built by cores\x360 or cores\xbox into
                   out\cores\<console>\; the folder's exe is then that game's launcher.
the game's standalone program and its game code library are built in build\pkg-<game>\
(the pinned LLVM's clang-cl, tools\fetch_toolchain.py --developer; RelWithDebInfo; the exe in
build\pkg-<game>\out\ and the library in out\game_code\, so the development build's out\
isn't touched) and tools\package.ps1 -App <program> -LinkGameData -CopySaves -GameCode puts
them into dist\<program>\: the exe, the game's code library (game_code\), its shader cache
and licences, the installed game data linked from the repo's game\<release id>\ (no second
copy), and the saves from out\nand if the folder has none. Its Mods tab rebuilds code mods
with the scripts in this checkout (the program knows where it was built from).
Games that can't be built yet are listed and skipped. Each build's log is in
build\pkg-<game>\package.log. Exit code 1 if any game failed.

  -Publish  the folders to publish instead, in dist\publish\<program>\ (GameCube / Wii games):
            the program (which holds no game code; in build\pub-<game>\, with
            RECOMP_BUILD_GAME_CODE=OFF so no game library is built there) and the kit the player's PC builds the game's code with from
            their own disc (tools\stage_build_kit.py: build scripts, a few runtime headers,
            recipes, clang, lld, Python, their licences). No game data, saves or generated
            code go in, and generated\<game>\ isn't needed. Needs Python 3.14+ (py -3).
  -OutDir   with -Publish: the folder the program folders go into instead of
            dist\publish (e.g. a player-test folder outside the checkout). Packaging
            again over an existing folder keeps what the player added (game\, saves,
            settings, mods, the built game code).
  -Hub      with -Publish: the hub only, RecompArch\RecompArch.exe: one launcher for every
            GameCube / Wii game (or the -Games ones), with the build kit; it installs
            whichever game's disc image it is given and builds that game's code
            (build\pub-hub\). This is what players get; the standalone programs are for
            developers.
  -Release  with -Publish -Hub: the release's version (v0.1.1): also makes its files next
            to the folder, RecompArch-<version>-windows-x64.zip (the download, and what the
            hub's updater takes the changed files from) and RecompArch-<version>-windows-x64-files.json
            (the list of files with their SHA-256), with tools\make_update_files.py, which
            also writes the list into the folder as update_files.json. Upload both to the release.
            The program's debug files (RecompArch.exe and .pdb) are then uploaded to the
            project's Sentry (tools\sentry_symbols.py), so crash reports of that build show its
            functions. A release's debug files can only come from the very build that is
            published, so the packaging fails without them (v0.1.38 went out without them).
            The program must have the public update keys in it (runtime\update\update_keys.inc), so its
            players' updates are signed ones; sign the release's files with tools\sign_release.ps1
            before uploading them (docs\signed-updates.md).
  -UploadSymbols  with -Publish -Hub, without -Release: upload the debug files of this package
            too (skipped, with a note, without sentry-cli and an auth token). Without either
            switch nothing is uploaded: a test package stays on this PC.
  -UnsignedUpdates  with -Release: goes on without update keys. That release's players update by
            GitHub's checksums alone, as before signed updates.
  -Vkd3dDll libvkd3d-shader-1.dll for the Vulkan and OpenGL backends (built with MinGW-w64:
            tools/build_vkd3d_windows.sh); default: $env:RECOMP_VKD3D_DLL. Without it the
            programs draw with Direct3D 11 only (their Vulkan and OpenGL say the DLL is missing);
            with -Release that is an error: every release has all three backends.
#>
param([string[]]$Games = @(), [switch]$Help, [switch]$Publish, [string]$OutDir = '', [switch]$Hub, [string]$Release = '',
      [string]$Vkd3dDll = $env:RECOMP_VKD3D_DLL, [switch]$UploadSymbols, [switch]$UnsignedUpdates)
if ($Help) { Get-Help $MyInvocation.MyCommand.Path -Detailed; exit 0 }
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
# vkd3d-shader for Vulkan/OpenGL (CMakeLists.txt RECOMP_VKD3D_DLL: copied next to each program)
$vkd3dArg = ''
if ($Vkd3dDll) {
    if (-not (Test-Path $Vkd3dDll)) { throw "-Vkd3dDll: $Vkd3dDll does not exist" }
    $vkd3dArg = "`"-DRECOMP_VKD3D_DLL=$((Resolve-Path $Vkd3dDll).Path)`""
} elseif ($Release) {
    # a release always has Direct3D 11, Vulkan and OpenGL (a first v0.1.38 package was made
    # without the DLL and only a warning said so)
    throw "-Release needs -Vkd3dDll (or RECOMP_VKD3D_DLL): every release has the Vulkan and OpenGL backends"
} else { Write-Warning "no -Vkd3dDll / RECOMP_VKD3D_DLL: the programs get no Vulkan or OpenGL" }
# a release that trusts no update key would accept unsigned updates for good: only when asked for
if ($Release -and -not $UnsignedUpdates -and
    -not (Select-String -Path (Join-Path $root 'runtime\update\update_keys.inc') -Pattern '^\s*\{ "[0-9a-f]{64}"' -Quiet)) {
    throw "runtime\update\update_keys.inc has no public update key: the project's owner makes them (docs\signed-updates.md), or -UnsignedUpdates"
}
# A release's program must call itself by the release's version. Without this the build took
# its version from git describe (tools\version.cmake), and a release is packaged before its tag
# exists: v0.1.52 was built from the commit its tag later named, but called itself
# v0.1.51-10-gb56f84e. The updater counts such a development build as v0.1.51, so every
# v0.1.52 player was offered v0.1.52 again after updating to it (Sentry RECOMPARCH-B: an update
# offer that came back after every update); v0.1.50 was v0.1.49-86-ga26f34c the same way.
# Set only in the cmd that builds the hub (below), not in this session's environment: run as
# .\tools\package_all.ps1 in a developer's own window, it would otherwise stay set there and
# every later build in that window would call itself the release (tools\tests\test_release_version.py).
$versionEnv = ''
if ($Release) {
    if ($Release -notmatch '^v\d+\.\d+\.\d+$') { throw "-Release: '$Release' is not a version like v0.1.1" }
    $versionEnv = "set `"RECOMP_VERSION=$Release`" && "
}
# "a,b" arrives as one string through powershell -File: split it
$Games = @($Games | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$publishDir = if ($OutDir) { [IO.Path]::GetFullPath($OutDir) } else { Join-Path $root 'dist\publish' }

# the MSVC x64 developer environment (cl, link, Windows SDK, VS's CMake and Ninja)
# Asks the Visual Studio Installer's vswhere.exe for the newest Visual Studio 17 (2022) or later
# that has the x64 C++ tools, of any edition or product; returns its folder, or nothing
function Find-VsWithCpp {
    $query = @('-latest', '-products', '*', '-version', '[17.0,',
               '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
               '-property', 'installationPath')
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not [IO.File]::Exists($locator)) { return $null }
    $found = & $locator @query
    $first = @($found | Where-Object { $_ }) | Select-Object -First 1
    if ($first) { return $first.Trim() }
    return $null
}
# Already inside a developer prompt (VSCMD_VER set): its environment is used as it is. Otherwise
# that installation's DevShell module sets it up here, x64 compiler for an x64 host, keeping the
# current folder; the banner and the rest of what it prints are thrown away.
if (-not $env:VSCMD_VER) {
    $vsDir = Find-VsWithCpp
    if (-not $vsDir) {
        Write-Host "No installed Visual Studio (2022 or newer) has the Desktop development with C++ workload"
        exit 1
    }
    Import-Module (Join-Path $vsDir 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $vsDir -SkipAutomaticLocation `
        -DevCmdArguments '-arch=x64 -host_arch=x64 -no_logo' | Out-Null
}
# The compiler: clang-cl, lld-link and llvm-mt of the LLVM release pinned in
# tools\fetch_toolchain.py, the same one players' game code is built with (fetched once into
# the toolchain cache: fetch_toolchain.py --developer). Visual Studio still gives the C++
# library and the Windows SDK. Named by full path: a build folder made with another compiler
# before is set up again by CMake on its own (a changed compiler clears its cache).
& py -3 (Join-Path $PSScriptRoot 'fetch_toolchain.py') --developer
if ($LASTEXITCODE -ne 0) { "fetching the pinned LLVM failed (tools\fetch_toolchain.py --developer)"; exit 1 }
$llvm = Join-Path (& py -3 (Join-Path $PSScriptRoot 'fetch_toolchain.py') --print-developer-dir) 'bin'
$env:PATH = "$llvm;$env:PATH"
$cl = (Join-Path $llvm 'clang-cl.exe') -replace '\\', '/'
$compiler = "`"-DCMAKE_C_COMPILER=$cl`" `"-DCMAKE_CXX_COMPILER=$cl`" " +
            "`"-DCMAKE_LINKER=$((Join-Path $llvm 'lld-link.exe') -replace '\\', '/')`" " +
            "`"-DCMAKE_MT=$((Join-Path $llvm 'llvm-mt.exe') -replace '\\', '/')`" -DRECOMP_REQUIRE_PINNED_LLVM=ON"
# a folder to publish: the programs don't name the folders of this PC (cmake\build_paths.cmake)
$shortPaths = if ($Publish) { '-DRECOMP_SHORT_PATHS=ON' } else { '' }

$failed = @()
foreach ($json in Get-ChildItem (Join-Path $root 'recipes\*\*\recipe.json') | Sort-Object FullName) {
    $game = $json.Directory.Name
    if ($Games.Count -and $game -notin $Games) { continue }
    if ($Publish -and $Hub) { continue }   # the hub only (built below)
    $r = Get-Content $json.FullName -Raw | ConvertFrom-Json
    $app = $r.app_name
    # what this game needs before its folder can be made
    if ($Publish -and $r.core -ne 'core_gc_wii') { "skip $game ($app): -Publish is for GameCube / Wii games"; continue }
    if ($r.core -eq 'core_gc_wii') {
        if (-not $Publish -and -not (Test-Path (Join-Path $root "generated\$game\sources.txt"))) {
            "skip $game ($app): no recompiled code yet (python tools\build_generated.py with the game installed)"; continue
        }
    } elseif ($r.core -in @('core_x360', 'core_xbox')) {
        if (-not (Test-Path (Join-Path $root "out\cores\$($r.console)\$app.exe"))) {
            "skip $game ($app): its program isn't built (cores\$($r.console), docs\adding-a-game.md)"; continue
        }
    } else { "skip $game ($app): core $($r.core) isn't supported"; continue }

    $bin = Join-Path $root $(if ($Publish) { "build\pub-$game" } else { "build\pkg-$game" })
    # the published program's folder gets no game code: its library isn't even built there
    $gameCode = if ($Publish) { '-DRECOMP_BUILD_GAME_CODE=OFF' } else { '' }
    "== $game -> $(if ($Publish) { $publishDir } else { 'dist' })\$app"
    New-Item -ItemType Directory -Force $bin | Out-Null
    $log = Join-Path $bin 'package.log'
    # cmd does the redirection: the log gets the tools' own bytes, and stderr isn't an error
    cmd /d /c "$versionEnv cmake -S `"$root`" -B `"$bin`" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo $shortPaths $compiler $gameCode -DRECOMP_GAMES=$game -DRECOMP_APP_NAME= -DRECOMP_APP_TITLE= `"-DRECOMP_OUT_DIR=$bin\out`" $vkd3dArg > `"$log`" 2>&1 && cmake --build `"$bin`" >> `"$log`" 2>&1"
    if ($LASTEXITCODE -ne 0) { "   build FAILED (log: $log)"; $failed += $game; continue }
    $pkg = Join-Path $PSScriptRoot 'package.ps1'
    if ($Publish) {
        & powershell -ExecutionPolicy Bypass -File $pkg -App $app -From (Join-Path $bin 'out') -Kit -DistDir $publishDir
    } else {
        & powershell -ExecutionPolicy Bypass -File $pkg -App $app -From (Join-Path $bin 'out') -LinkGameData -CopySaves -GameCode
    }
    if ($LASTEXITCODE -ne 0) { "   packaging FAILED"; $failed += $game }
}
# the hub: every game in one program (RECOMP_GAMES as a ;-list), no game code. The Xbox and
# Xbox 360 games too (owner decision D6, Dec 18 2026: the console families are always in the
# package; batch 10): the program is built with their cores (-DRECOMP_BUILD_CORES=ON; no game of
# theirs is built either, cmake/cores.cmake), and its kit gets what their libraries are built
# with on the player's PC and the cores' runtime (package.ps1 -CoresBuild).
if ($Publish -and $Hub) {
    $hubGames = @(Get-ChildItem (Join-Path $root 'recipes\*\*\recipe.json') | Sort-Object FullName | Where-Object {
        (Get-Content $_.FullName -Raw | ConvertFrom-Json).core -in @('core_gc_wii', 'core_x360', 'core_xbox') -and
        (-not $Games.Count -or $_.Directory.Name -in $Games) } | ForEach-Object { $_.Directory.Name })
    $bin = Join-Path $root 'build\pub-hub'
    "== hub ($($hubGames -join ', ')) -> $publishDir\RecompArch"
    # CMake reads a toolchain file only when it first sets a build folder up. A folder made by an
    # earlier version of this script (before cmake/llvm-toolchain.cmake was passed) never ran it, so
    # its cache lacks the "pinned LLVM" mark that RECOMP_BUILD_CORES checks and configure stops
    # ("RECOMP_BUILD_CORES needs the pinned LLVM"; v0.1.54's first try): start that folder afresh,
    # as tools/package_linux_hub.sh does.
    $cache = Join-Path $bin 'CMakeCache.txt'
    if ((Test-Path $cache) -and -not (Select-String -Path $cache -Pattern '^RECOMP_PINNED_LLVM:' -Quiet)) {
        "   (the hub's build folder predates the pinned-LLVM toolchain file: starting it afresh)"
        Remove-Item -Recurse -Force $bin
    }
    New-Item -ItemType Directory -Force $bin | Out-Null
    $log = Join-Path $bin 'package.log'
    # the cores' toolkits at their pinned commits with RecompArch's patches (once; then from the cache)
    # (cmd does the redirection: under 'Stop' a native program's stderr would be an error here)
    foreach ($key in 'rexglue', 'xboxrecomp') {
        cmd /d /c "py -3 `"$(Join-Path $PSScriptRoot 'fetch_cores.py')`" $key >> `"$log`" 2>&1"
        if ($LASTEXITCODE -ne 0) { "   fetching $key FAILED (log: $log)"; $failed += 'hub' }
    }
    # (the cores' ExternalProjects take the pinned LLVM's folder from cmake/llvm-toolchain.cmake,
    # the windows-clang preset's toolchain file: the same compilers as $compiler names)
    $toolchain = "`"-DCMAKE_TOOLCHAIN_FILE=$((Join-Path $root 'cmake\llvm-toolchain.cmake') -replace '\\', '/')`""
    # Every package has the Nintendo 3DS: the build stops when its source can't be fetched (cmake/n3ds.cmake). Who wants a
    # package for himself without it: $env:RECOMP_WITHOUT_N3DS = '1'; never for a release
    if ($env:RECOMP_WITHOUT_N3DS -eq '1' -and $Release) { throw 'RECOMP_WITHOUT_N3DS is set: a release has the Nintendo 3DS' }
    $n3ds = if ($env:RECOMP_WITHOUT_N3DS -eq '1') { Write-Warning 'without the Nintendo 3DS (RECOMP_WITHOUT_N3DS)'; '-DRECOMP_N3DS=OFF -DRECOMP_REQUIRE_N3DS=OFF -DRECOMP_REQUIRE_WIIU_FONT=ON' }
            else { '-DRECOMP_N3DS=ON -DRECOMP_REQUIRE_N3DS=ON -DRECOMP_REQUIRE_WIIU_FONT=ON' }
    if ($failed -notcontains 'hub') {
        # ($versionEnv: with -Release, the release's version for both cmake calls; tools\version.cmake reads it)
        cmd /d /c "$versionEnv cmake -S `"$root`" -B `"$bin`" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo $shortPaths $toolchain $compiler -DRECOMP_BUILD_GAME_CODE=OFF -DRECOMP_BUILD_CORES=ON $n3ds `"-DRECOMP_GAMES=$($hubGames -join ';')`" -DRECOMP_APP_NAME=RecompArch -DRECOMP_APP_TITLE= `"-DRECOMP_OUT_DIR=$bin\out`" $vkd3dArg >> `"$log`" 2>&1 && cmake --build `"$bin`" >> `"$log`" 2>&1"
        if ($LASTEXITCODE -ne 0) { "   build FAILED (log: $log)"; $failed += 'hub' }
    }
    if ($failed -notcontains 'hub') {
        & powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'package.ps1') -App RecompArch -From (Join-Path $bin 'out') -Kit -DistDir $publishDir -CoresBuild $bin
        if ($LASTEXITCODE -ne 0) { "   packaging FAILED"; $failed += 'hub' }
        else {
            # never any game's code in a folder to publish: no console family library of a game
            # (those are made from the player's disc) and no game's own program
            $gameCode = @(Get-ChildItem (Join-Path $publishDir 'RecompArch') -Recurse -File -Include 'recomparch_x360.dll', 'recomparch_xbox.dll', 'RecompArch_*.exe' -ErrorAction SilentlyContinue)
            if ($gameCode.Count) { "   game code in the package: $($gameCode.FullName -join ', ')"; $failed += 'hub' }
        }
    }
    if ($failed -notcontains 'hub' -and ($Release -or $UploadSymbols)) {
        # the program's debug files to Sentry, for the crash reports players send of this build
        # (tools\sentry_symbols.py), only for a release or when asked for: with -UploadSymbols
        # skipped without sentry-cli and a token, not an error; for a release --require, and the
        # packaging fails without them
        $symArgs = @((Join-Path $PSScriptRoot 'sentry_symbols.py'), (Join-Path $bin 'out\RecompArch.exe'), (Join-Path $bin 'out\RecompArch.pdb'))
        if ($Release) { $symArgs += '--require' }
        & py -3 @symArgs
        if ($Release -and $LASTEXITCODE -ne 0) { "   debug files NOT uploaded to Sentry: a release needs them (sentry auth status)"; $failed += 'hub' }
    }
    if ($Release -and $failed -notcontains 'hub') {
        # the release's files: the zip players download (each file stored on its own, so the
        # updater can take single files out of it) and the list of files
        $base = Join-Path $publishDir "RecompArch-$Release-windows-x64"
        & py -3 (Join-Path $PSScriptRoot 'make_update_files.py') --dir (Join-Path $publishDir 'RecompArch') --version $Release --zip "$base.zip" --manifest "$base-files.json"
        if ($LASTEXITCODE -ne 0) { "   release files FAILED"; $failed += 'hub' }
        else {
            # the finished zip, read whole: no known console key in it (README.md says so)
            & py -3 (Join-Path $PSScriptRoot 'check_packages.py') "$base.zip"
            if ($LASTEXITCODE -ne 0) { "   the package check FAILED"; $failed += 'hub' }
        }
        if ($failed -notcontains 'hub') { "   next: the owner signs the release's files (tools\sign_release.ps1), then they can be uploaded" }
    }
}
if ($failed.Count) { "failed: $($failed -join ', ')"; exit 1 }
"done: the game folders are in $(if ($Publish) { $publishDir } else { Join-Path $root 'dist' })"
