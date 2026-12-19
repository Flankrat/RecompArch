#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Plays one scripted-input file (docs/tas.md) against a private throwaway duplicate of a test save,
# so runs never change each other's saves; the Linux counterpart of tools/tas_run.ps1.
#   tools/tas_run.sh -s tools/tas/<script>.tas [-6] [-S base|full|none|<folder>] [-t tag]
#                    [-T seconds] [-F] [-x scale] [-e exe] [-a "more args"]
# A machine without a screen needs an X server running and DISPLAY set first (docs/linux.md).
# Collects into out/tas: <tag>.log, <tag>.csv (telemetry) and shots/<tag>/; prints
# "<tag> : OK", "<tag> : TIMEOUT" or "<tag> : FAILED (exit N)" and the first failure lines.
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

script=""
fps60=0
save="base"
tag=""
seconds=600
full=0
scale=1
exe="$root/out/RecompArch"
extra=""
while getopts "s:6S:t:T:Fx:e:a:" opt; do
    case "$opt" in
        s) script="$OPTARG" ;;
        6) fps60=1 ;;
        S) save="$OPTARG" ;;
        t) tag="$OPTARG" ;;
        T) seconds="$OPTARG" ;;
        F) full=1 ;;
        x) scale="$OPTARG" ;;
        e) exe="$OPTARG" ;;
        a) extra="$OPTARG" ;;
        *) exit 2 ;;
    esac
done

if [ -z "$script" ] || [ ! -f "$script" ]; then
    echo "No such script: $script"
    exit 2
fi
script="$(cd "$(dirname "$script")" && pwd)/$(basename "$script")"
exe="$(cd "$(dirname "$exe")" && pwd)/$(basename "$exe")"
exedir="$(dirname "$exe")"

if [ -z "$tag" ]; then
    tag="$(basename "$script")"
    tag="${tag%.*}"
    if [ "$fps60" = 1 ]; then tag="${tag}_60"; else tag="${tag}_30"; fi
fi

# every run starts from an untouched copy of the save, so runs don't affect each other
tasdir="$root/out/tas"
mkdir -p "$tasdir"
nand="$root/out/tasnand/run_$tag"
rm -rf "$nand"
if [ "$save" = none ]; then
    mkdir -p "$nand"
else
    if [ ! -d "$root/out/tasnand/$save" ]; then
        echo "save folder not found: $root/out/tasnand/$save"
        exit 2
    fi
    cp -r "$root/out/tasnand/$save" "$nand"
fi
csv="$tasdir/$tag.csv"

args=(--nobox --skip-launcher --tas "$script" --telemetry "$csv" --nand "$nand")
[ "$fps60" = 1 ] && args+=(--60fps)
# low impact unless -F, so the machine stays usable while it runs
run=()
if [ "$full" = 0 ]; then
    args+=(--mute --scale "$scale")
    run=(nice -n 10)
fi
if [ -n "$extra" ]; then
    read -r -a more <<< "$extra"
    args+=("${more[@]}")
fi

marker="$(mktemp)"   # its time is the start time: shots newer than it are this run's
(cd "$exedir" && "${run[@]}" timeout -k 5 "$seconds" "$exe" "${args[@]}" >/dev/null 2>&1)
status=$?
sleep 0.3

log="$tasdir/$tag.log"
[ -f "$exedir/RecompArch.log" ] && cp -f "$exedir/RecompArch.log" "$log"

# shot names repeat between frame rates, so each run keeps its own
if test -d "$exedir/shots"; then
    shots=()
    while IFS= read -r -d '' f; do shots+=("$f"); done \
        < <(find "$exedir/shots" -maxdepth 1 -type f -name '*.bmp' -newer "$marker" -print0)
    if [ "${#shots[@]}" -gt 0 ]; then
        mkdir -p "$tasdir/shots/$tag"
        mv -f "${shots[@]}" "$tasdir/shots/$tag/"
    fi
fi
rm -f "$marker"

fails=""
[ -f "$log" ] && fails="$(grep -F -e 'TAS: FAIL' -e '[E]' "$log")"
if [ "$status" = 0 ] && [ -z "$fails" ]; then
    result="OK"
elif [ "$status" = 124 ] || [ "$status" = 137 ]; then
    result="TIMEOUT"
else
    result="FAILED (exit $status)"
fi
echo "$tag : $result"
[ -n "$fails" ] && printf '%s\n' "$fails" | head -n 5
exit 0
