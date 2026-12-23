#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Makes tools/ps3_test/ppu_referee.inc anew: what a PowerPC, played by QEMU, gets for every case of
# ppu_cases.cpp. Needed only when the cases change. Takes about two minutes of processor time.
#   sudo apt-get install g++-powerpc64-linux-gnu qemu-user
#   tools/ps3_test/make_referee.sh [FILE]
set -e
here=$(cd "$(dirname "$0")" && pwd)
to=${1:-$here/ppu_referee.inc}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
powerpc64-linux-gnu-g++ -std=c++20 -O2 -static -o "$work/referee" "$here/ppu_cases.cpp"
{
    echo "// Made by make_referee.sh. The results of each instruction's cases, boiled down to one number, from QEMU's PowerPC."
    qemu-ppc64 -cpu power8 "$work/referee"
} > "$work/list"
cp "$work/list" "$to"
echo "$(grep -c '^{' "$to") instructions"
