# SPDX-License-Identifier: GPL-3.0-or-later
# Collects a playable build into a self-contained folder dist/<program> (no game data is
# included).
#   powershell -ExecutionPolicy Bypass -File tools/package.ps1 [-App <program name>]
# -App: the exe in out/ to package without ".exe": RecompArch (all games) or a game's
# standalone program (its recipe's app_name, e.g. RecompArch_BlackKnight). Default: the most
# recently built program in out/.
# The folder is portable: everything the program writes (installed game data in game/,
# saves in nand/, config.ini, the log, mods, new shaders) goes next to the exe, and paths in
# config.ini inside the folder are stored relative to it, so the folder can be copied or
# moved to another PC. On first run the exe asks for the player's disc image and installs
# the data into game/.
# A game of another core (Xbox 360, Xbox) also gets its own program: the folder's exe is the
# launcher (that game's standalone build) and the program, built by cores/x360 or cores/xbox
# into out/cores/<console>/, goes to cores/<console>/ inside the folder with its libraries
# and licences, where the launcher starts it.
# For the developer's own folders (tools/package_all.ps1):
#   -LinkGameData  game/<release id> in the folder links (NTFS junction) to the repo's
#                  installed game/<release id> instead of being installed again
#   -CopySaves     copies out/nand (saves, memory cards) into the folder if it has none yet
#   -From          the build's output folder (default out; RECOMP_OUT_DIR of the build)
#   -GameCode      copies the game's code library the build made (out/game_code/<game>.dll
#                  and its icon): never for a folder to publish, it is made from the disc
# For the folder to publish (the program holds no game code; the player's PC builds it):
#   -Kit           adds what the player's PC builds the game's code with: the build scripts,
#                  the runtime's headers a game is built with, recipes, clang, lld and Python with their licences
#                  (tools/stage_build_kit.py; needs Python 3.14+ here)
#   -DistDir       the folder the program's folder goes into (default dist), e.g.
#                  dist\publish, so it never mixes with a folder that holds game data
#   -CoresBuild    with -Kit: the program's build folder, built with -DRECOMP_BUILD_CORES=ON: the
#                  kit also gets what an Xbox / Xbox 360 game's library is built with on the
#                  player's PC, and the cores' runtime (ReXGlue's DLLs) the game plays with
#                  (tools/stage_build_kit.py --cores-build; batch 10)
param([string]$App = "", [switch]$LinkGameData, [switch]$CopySaves, [string]$From = "", [switch]$Kit, [string]$DistDir = "",
      [switch]$GameCode, [string]$CoresBuild = "")
if ($Kit -and $GameCode) { throw "-Kit (a folder to publish) and -GameCode (the game's code) don't go together" }
$root = Split-Path -Parent $PSScriptRoot
$outDir = if ($From) { (Resolve-Path $From).Path } else { Join-Path $root "out" }
if (-not $App) {
    # newest program in out/ (not the helper tools)
    $pick = Get-ChildItem $outDir -Filter *.exe -ErrorAction SilentlyContinue |
        Where-Object { $_.BaseName -notlike 'recomparch_*' -and $_.BaseName -ne 'RecompArch-Updater' } |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $pick) { throw "build first (cmake --build --preset windows-clang)" }
    $App = $pick.BaseName
}
$dist = if ($DistDir) { Join-Path $DistDir $App } else { Join-Path $root "dist\$App" }
$exe = Join-Path $outDir "$App.exe"
if (-not (Test-Path $exe)) { throw "out\$App.exe does not exist: build it first (RECOMP_GAMES picks the program)" }
"packaging $App"
New-Item -ItemType Directory -Force $dist | Out-Null
Copy-Item $exe $dist -Force
# vkd3d-shader for the Vulkan and OpenGL backends (loaded at run time; the build copies it next
# to the exe when RECOMP_VKD3D_DLL is given: tools/build_vkd3d_windows.sh). Its licence is in
# out\licenses, copied below. Without it the program draws with Direct3D 11 only.
$vkd3d = Join-Path $outDir "libvkd3d-shader-1.dll"
if (Test-Path $vkd3d) { Copy-Item $vkd3d $dist -Force; "  + libvkd3d-shader-1.dll" }
else { Write-Warning "no out\libvkd3d-shader-1.dll: this package has no Vulkan or OpenGL" }
# the Kinect driver library and its libusb (batch 13, cmake/kinect.cmake): loaded only when a
# player picks a Kinect for a game; libusb (LGPL-2.1) is a library of its own, replaceable
foreach ($lib in 'recomparch_kinect.dll', 'libusb-1.0.dll') {
    $p = Join-Path $outDir $lib
    if (Test-Path $p) { Copy-Item $p $dist -Force; "  + $lib" }
    else { Write-Warning "no out\$lib`: this package has no real-Kinect support" }
}
# the consoles whose family is a library beside the program (cmake/library_consoles.cmake): the build's list names them; each
# must be there, or the package would show a console it can't play. Files a library needs besides: console_files\<console>\
$consoleList = Join-Path $outDir "library_consoles.txt"
if ($App -eq 'RecompArch' -and (Test-Path $consoleList)) {
    foreach ($entry in @(Get-Content $consoleList | Where-Object { $_.Trim() })) {
        $console, $lib = $entry.Trim() -split ' ', 2
        if ($console -eq 'madeup') { throw "out\ was built with the made-up test console (RECOMP_MADEUP_CONSOLE): not for a package" }
        if (-not (Test-Path (Join-Path $outDir $lib))) { throw "out\$lib does not exist: build it first (out\library_consoles.txt names it)" }
        Copy-Item (Join-Path $outDir $lib) $dist -Force
        $files = Join-Path $outDir "console_files\$console"
        if (Test-Path $files) {
            New-Item -ItemType Directory -Force (Join-Path $dist "console_files") | Out-Null
            Copy-Item $files (Join-Path $dist "console_files") -Recurse -Force
        }
        "  + $lib"
    }
}
# the hub's updater (runtime/ui/updater.h): installs a downloaded update while the hub is closed
$updater = Join-Path $outDir "RecompArch-Updater.exe"
if ($App -eq 'RecompArch' -and (Test-Path $updater)) { Copy-Item $updater $dist -Force }
# README.md with the address of this build's source, and licenses\SOURCE.txt
& py -3 (Join-Path $PSScriptRoot "package_texts.py") --stamp $dist
if ($LASTEXITCODE -ne 0) { throw "writing README.md and licenses\SOURCE.txt failed" }
# webcam body tracking (batch 14; cmake/pose.cmake): ONNX Runtime and the MediaPipe pose models in
# pose\, loaded only when a game's Kinect input is set to Webcam; their licences are in out\licenses
$pose = Join-Path $outDir "pose"
if (Test-Path (Join-Path $pose "onnxruntime.dll")) {
    New-Item -ItemType Directory -Force (Join-Path $dist "pose") | Out-Null
    Copy-Item (Join-Path $pose "*") (Join-Path $dist "pose") -Force
    "  + pose\ (ONNX Runtime, the pose models)"
}
else { Write-Warning "no out\pose\onnxruntime.dll: this package has no webcam body tracking" }
# the program's licence has to go with the binary
Copy-Item (Join-Path $root "LICENSE") $dist -Force
# who and what the program builds on (Dolphin, BlackKnightRecomp, the libraries); README.md links to it
Copy-Item (Join-Path $root "CREDITS.md") $dist -Force
# the libraries' licences, which the build collects in out\licenses
New-Item -ItemType Directory -Force (Join-Path $dist "licenses") | Out-Null
Copy-Item (Join-Path $outDir "licenses\*") (Join-Path $dist "licenses") -Recurse -Force
# the game's recipe (by app_name): its core and releases
$recipe = $null
$gameId = $null   # its recipe folder's name: the library is game_code/<that>.dll
foreach ($j in Get-ChildItem (Join-Path $root "recipes\*\*\recipe.json")) {
    $r = Get-Content $j.FullName -Raw | ConvertFrom-Json
    if ($r.app_name -eq $App) { $recipe = $r; $gameId = $j.Directory.Name }
}
if ($GameCode) {
    $lib = Join-Path $outDir "game_code\$gameId.dll"
    if (-not $gameId -or -not (Test-Path $lib)) { throw "$lib does not exist: build it first (it needs generated\$gameId\)" }
    New-Item -ItemType Directory -Force (Join-Path $dist "game_code") | Out-Null
    Get-ChildItem (Join-Path $outDir "game_code") -Filter "$gameId.*" |
        Where-Object { $_.Extension -in '.dll', '.ico', '.png' } |
        Copy-Item -Destination (Join-Path $dist "game_code") -Force
    "  + game_code\$gameId.dll"
}
# another core's game: its program and everything next to it (libraries, licences)
if ($recipe -and $recipe.core -in @("core_x360", "core_xbox")) {
    $console = $recipe.console
    $progDir = Join-Path $root "out\cores\$console"
    if (-not (Test-Path (Join-Path $progDir "$App.exe"))) { throw "out\cores\$console\$App.exe does not exist: build cores\$console first" }
    $to = Join-Path $dist "cores\$console"
    New-Item -ItemType Directory -Force $to | Out-Null
    Copy-Item (Join-Path $progDir "$App.exe") $to -Force
    Get-ChildItem $progDir -Filter *.dll | Copy-Item -Destination $to -Force
    if (Test-Path (Join-Path $progDir "licenses")) { Copy-Item (Join-Path $progDir "licenses") $to -Recurse -Force }
    "  + cores\$console\$App.exe"
}
if ($Kit) {
    $coresArgs = @()
    if ($CoresBuild) { $coresArgs = @('--cores-build', $CoresBuild) }
    & py -3 (Join-Path $PSScriptRoot "stage_build_kit.py") --dest $dist --app $App @coresArgs
    if ($LASTEXITCODE -ne 0) { throw "staging the build kit failed" }
    "  + build kit (tools, the runtime's headers a game is built with, recipes, clang, lld, Python$(if ($CoresBuild) { '; the Xbox and Xbox 360 cores' }))"
}
if ($LinkGameData -and $recipe) {
    New-Item -ItemType Directory -Force (Join-Path $dist "game") | Out-Null
    foreach ($rel in $recipe.releases) {
        $id = if ($rel.game_id) { $rel.game_id } else { $rel.id }
        $src = Join-Path $root "game\$id"
        $link = Join-Path $dist "game\$id"
        if ((Test-Path $src) -and -not (Test-Path $link)) {
            New-Item -ItemType Junction -Path $link -Target $src | Out-Null
            "  + game\$id -> $src"
        }
    }
}
if ($CopySaves -and -not ($recipe -and $recipe.core -in @("core_x360", "core_xbox")) -and (Test-Path (Join-Path $root "out\nand")) -and -not (Test-Path (Join-Path $dist "nand"))) {
    Copy-Item (Join-Path $root "out\nand") (Join-Path $dist "nand") -Recurse
    "  + nand (saves copied from out\nand)"
}
# Shader binaries made here: the key lists from data/shadercache and those a development build
# collected in out/shadercache become ready shader binaries on this Windows machine (D3DCompile),
# so a fresh install skips the first-run compile; Wine and Proton players then need no
# shader compiler from Wine for them.
$dstCache = Join-Path -Path $dist -ChildPath 'shadercache'
New-Item -ItemType Directory -Force $dstCache | Out-Null
# (left from an earlier package; they are made again below)
Remove-Item (Join-Path $dstCache "*.cso") -Force -ErrorAction SilentlyContinue
foreach ($kind in "vs", "ps") {
    $k = "$($kind)_keys.bin"
    $bytes = [byte[]]@()   # the key lists, one after another
    # (the development build keeps a list per game, <kind>_keys_<game id>.bin: all of them)
    $srcs = @((Join-Path $root "data\shadercache\$k"), (Join-Path $root "out\shadercache\$k"))
    $srcs += @(Get-ChildItem (Join-Path $root "out\shadercache") -Filter "$($kind)_keys_*.bin" -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
    $srcs += (Join-Path $dstCache $k)
    foreach ($s in $srcs) {
        if (Test-Path $s) { $bytes = [byte[]]($bytes + [IO.File]::ReadAllBytes($s)) }
    }
    # (a key may be in there more than once: the precompile step drops the repeats)
    [IO.File]::WriteAllBytes((Join-Path $dstCache $k), $bytes)
}
# (piped: the program is a windowed one, which PowerShell only waits for when its output goes
# somewhere)
& $exe --precompile-shaders $dstCache | Out-Host
if ($LASTEXITCODE -ne 0) { throw "Precompiling the shader cache failed (exit code $LASTEXITCODE)" }
# (no pipeline lists are shipped: each game records its own on first play, renderer.cpp RememberPipeline)
# where the player's games go: the hub (no recipe of its own: several games) gives each game a
# folder, games\<game>\ (runtime/game_folder.h); a one-game program uses game\<game ID>\
$hub = -not $recipe
$aboutDir = Join-Path $dist $(if ($hub) { 'games' } else { 'game' })
New-Item -ItemType Directory -Force $aboutDir | Out-Null
$where = if ($hub) { "games\<game>\, one folder per game (its install in game\<game ID>\, its code,
saves, settings and mods next to it)" } else { "this folder (game\<game ID>\)" }
$extras = if ($hub) { "games\<game>\" } else { "" }
@"
You don't need to put anything here. Start $App.exe and select your own disc image
(ISO, RVZ, WIA or WBFS; for an Xbox or Xbox 360 game an ISO, or the default.xex /
default.xbe of the extracted game folder) in the file dialog, wherever it is on your PC. The launcher
installs the game data into $where; the image is not needed afterwards.

This whole program folder is portable: the game data, saves, settings and mods all stay
inside it, so you can copy or move it (for example to another PC) and keep playing. It
contains files from your own copy of the game, so it is for your own use: don't share or
upload it.

Extras you can add yourself:
  $($extras)textures\<game ID>\...          (Dolphin-format HD texture pack; the folder is
                                            named by the game ID, e.g. RENE8P)
  $($extras)mods\<mod name>\...             (mods that replace game files; you can also get them
                                            inside the game, under Mods > Get mods)
"@ | Set-Content (Join-Path $aboutDir "ABOUT_THIS_FOLDER.txt")
"package made in $dist"
