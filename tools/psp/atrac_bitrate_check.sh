#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# atrac_bitrate_check.sh - compare our ATRAC bit rate (families/psp/atrac_bitrate.h) with FFmpeg's reading of the
# same RIFF .at3 files (our own test files, made with atracdenc: tools/psp/at3_material.sh).
#
# Usage: atrac_bitrate_check.sh BITRATE_TEST ATRAC_TEST FILE.at3...
#   BITRATE_TEST  build of psp_atrac_bitrate_test (exhaustive self-check, and "CODEC BPF" -> "kbps bits/s")
#   ATRAC_TEST    build of psp_atrac_test (PPSSPP's RIFF parser: frame size, our rate through Track::Bitrate(), header)
# Needs ffprobe. For each file it checks:
#   1. the rate through PPSSPP's parser (what sceAtracGetBitrate hands a game) equals the unit's own answer;
#   2. our bits a second equal FFmpeg's bit_rate to within 8 bit/s inclusive (the header stores whole bytes a second,
#      so the exact 132,300 bit/s of a 384-byte ATRAC3 stream is written as 16,537 bytes = 132,296 bit/s);
#   3. our kbit/s equal FFmpeg's bit_rate (or that plus 8 bit/s) rounded to the nearest kbit/s.
# Exit 0 when every check passes, 1 otherwise. Prints one line per file.
set -u
BT=$1; AT=$2; shift 2
fail=0
"$BT" || fail=1                      # the exhaustive self-check first
for f in "$@"; do
	ff=$(ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,bit_rate -of default=nw=1 "$f")
	ffname=$(sed -n 's/^codec_name=//p' <<< "$ff"); ffrate=$(sed -n 's/^bit_rate=//p' <<< "$ff")
	line=$("$AT" "$f" /dev/null 2>/dev/null | grep '^codec ')
	bpf=$(sed -n 's/.*bytes per frame \([0-9]*\),.*/\1/p' <<< "$line")
	ours_track=$(sed -n 's/.*bit rate (ours) \([0-9]*\) kbit.*/\1/p' <<< "$line")
	case "$ffname" in atrac3) codec=0x1001 ;; atrac3p) codec=0x1000 ;; *) codec=0 ;; esac
	read -r kbps bps <<< "$("$BT" $codec "${bpf:-0}")"
	ok=1
	[ -n "$bpf" ] && [ "$codec" != 0 ] && [[ "$ffrate" =~ ^[0-9]+$ ]] || ok=0
	if [ $ok = 1 ]; then
		[ "$ours_track" = "$kbps" ] || ok=0                                    # 1.
		d=$((bps - ffrate)); [ ${d#-} -le 8 ] || ok=0                         # 2. (a fraction >= 15/16 byte gives exactly 8: rev-185h)
		lo=$(( (ffrate + 500) / 1000 )); hi=$(( (ffrate + 8 + 500) / 1000 ))  # 3. FFmpeg's rate can be up to 8 bit/s low, which
		[ "$kbps" = $lo ] || [ "$kbps" = $hi ] || ok=0                        #    may sit just under a rounding edge: either side
	fi
	echo "$( [ $ok = 1 ] && echo OK || echo FAIL ) $(basename "$f"): $ffname, $bpf bytes/frame; ours $kbps kbit/s ($bps bit/s), through the parser ${ours_track:-?}; FFmpeg ${ffrate:-?} bit/s"
	[ $ok = 1 ] || fail=1
done
exit $fail
