# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
Signs a packaged release for the updater (docs/signed-updates.md). The project's owner runs it himself,
in his own window: it asks for the key's passphrase.

.DESCRIPTION
Usage (from the repository's folder, after the release's files were made and before they are uploaded):
  powershell -ExecutionPolicy Bypass -File tools\sign_release.ps1 -Version v1.2.3 -Dir <release folder>
      -Notes <notes.md> -Key <key file> [-Previous <last release's recomparch-update.txt>] [-Minimum v1.2.0]
      [-PreviousKey <public key, 64 hex digits>] [-AlsoKey <key file>] [-Retire <key id>] [-Days 400] [-Commit <40 digits>]
      [-Tool <recomparch_update_sign.exe>]
  ... -Check     only checks a folder that is signed already (no key needed): exit code 0 when right

Writes <release folder>\recomparch-update.txt. Upload it to the release with the other files; the
same file goes to every other address in tools\update_addresses.txt.

  -PreviousKey  only when the keys were changed since the last release: the public key that signed its
         file (in that version's runtime\update\update_keys.inc).
  -Commit  the commit the release was built from (default: the version's tag, then the checkout's HEAD,
         which is another one when the checkout has moved on since). With -Check: must be the signed one.
  -Tool  the signing program, built with this source (default: build\pub-hub\out\
         recomparch_update_sign.exe, then out\). It holds the same public keys as the release, so
         a file it accepts is one players' programs accept.
#>
param([string]$Version, [string]$Dir, [string]$Notes, [string]$Key, [string]$Previous, [string]$PreviousKey, [string]$Minimum, [string]$AlsoKey,
      [string]$Retire, [int]$Days = 400, [string]$Commit, [string]$Tool, [switch]$Check, [switch]$Help)
if ($Help -or -not $Version -or -not $Dir -or (-not $Check -and (-not $Notes -or -not $Key))) {
    Get-Help $PSCommandPath -Detailed
    if ($Help) { exit 0 } else { exit 2 }
}
$root = Split-Path -Parent $PSScriptRoot
if (-not $Tool) {
    $Tool = @("$root\build\pub-hub\out\recomparch_update_sign.exe", "$root\out\recomparch_update_sign.exe") |
        Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Tool) { Write-Host 'recomparch_update_sign.exe is not built (or name it with -Tool)'; exit 1 }
}
if ($Check) {
    $more = @(if ($Commit) { '--commit', $Commit })
    & $Tool verify --dir $Dir --version $Version @more
    exit $LASTEXITCODE
}
$more = @()
if ($Previous) { $more += '--previous', $Previous }
if ($PreviousKey) { $more += '--previous-key', $PreviousKey }
if ($Minimum) { $more += '--minimum', $Minimum }
if ($AlsoKey) { $more += '--also-key', $AlsoKey }
if ($Retire) { $more += '--retire', $Retire }
if (-not $Commit) { $Commit = git -C $root rev-parse "$Version^{commit}" 2>$null }
if (-not $Commit) { $Commit = git -C $root rev-parse HEAD }
& $Tool sign --dir $Dir --version $Version --notes $Notes --key $Key --days $Days --commit $Commit.Trim() `
    --addresses (Join-Path $PSScriptRoot 'update_addresses.txt') @more
exit $LASTEXITCODE
