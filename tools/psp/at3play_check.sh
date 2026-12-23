#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Plays RecompArch's ATRAC test program (tools/tests/psp/at3play) through sceAtrac in psp_play and FAILS unless the library
# answers what it should and the sound is the tone that went in.
#   tools/psp/at3play_check.sh PSP_PLAY PPSSPP_DIR WORK TONE_ATRAC3.at3 TONE_ATRAC3PLUS.at3 [EBOOT.PBP]
# PSP_PLAY    a built psp_play (families/psp); PPSSPP_DIR the fetched PPSSPP source (its assets/ = psp_play's DATA)
# WORK        work folder (cleared first)
# TONE_*      our own files made by atracdenc from FFmpeg's tone (440 Hz left, 1 kHz right, 4 s; ATRAC3 132 kbit/s,
#             ATRAC3+ 2048 bytes per frame with the PSP's 52-byte fmt chunk). Never game files.
# EBOOT.PBP   at3play already built; without it, it is built with podman and the pspdev image (PSPSDK, BSD)
# Three cases: ATRAC3, ATRAC3+, ATRAC3 with a RIFF 'smpl' loop chunk (1 s..2 s) added here and 2 loops asked for.
# Each must give at3play.txt's expected lines (bit rate, end sample, loop points, samples, end flag) and 440/1000 Hz.
# The expected samples include PPSSPP's older context's behaviour: the encoder's start offset is skipped, and a loop
# pass runs on to the end of the frame holding the loop end (819 samples here; not checked against a PSP).
# UBSan: psp_play is run with reports recovering; any report fails the check, except one known from the PSP family's
# file system (Common/StringUtils.h, memcmp with a null pointer from sceIoDopen), which has nothing to do with ATRAC.
set -u
[ $# -ge 5 ] || { sed -n '3,17p' "$0"; exit 1; }
PLAY=$1 PP=$2 W=$3 T3=$4 T3P=$5 EBOOT=${6:-}
HERE=$(cd "$(dirname "$0")" && pwd)
ulimit -f 2000000
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:use_sigaltstack=0} UBSAN_OPTIONS=halt_on_error=0:print_stacktrace=1
rm -rf "$W"; mkdir -p "$W"
if [ -z "$EBOOT" ]; then
  mkdir -p "$W/src"; cp "$HERE/../tests/psp/at3play/at3play.c" "$HERE/../tests/psp/at3play/Makefile" "$W/src/"
  podman run --rm --network none -v "$W/src:/src" -w /src docker.io/pspdev/pspdev:latest make > "$W/make.log" 2>&1 \
    || { echo "FAIL: at3play didn't build"; tail -20 "$W/make.log"; exit 1; }
  EBOOT=$W/src/EBOOT.PBP
fi
# the loop copy: a RIFF 'smpl' chunk (public RIFF layout: 9 words, then 6 words per loop) before the 'data' chunk
python3 -I - "$T3" "$W/tone_loop.at3" <<'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
at = 12
while at + 8 <= len(d):
    tag, size = d[at:at + 4], struct.unpack('<I', d[at + 4:at + 8])[0]
    if tag == b'data': break
    at += 8 + size + (size & 1)
smpl = struct.pack('<9I', 0, 0, 22675, 60, 0, 0, 0, 1, 0) + struct.pack('<6I', 0, 0, 44100, 88199, 0, 0)
out = bytearray(d[:at] + b'smpl' + struct.pack('<I', len(smpl)) + smpl + d[at:])
out[4:8] = struct.pack('<I', len(out) - 8)
open(sys.argv[2], 'wb').write(out)
EOF
status=0
check() {   # name file loops "expected lines" hz_tolerance
  local S="$W/ms_$1"; mkdir -p "$S"; cp "$2" "$S/tone.at3"; [ "$3" -gt 0 ] && echo "$3" > "$S/loops.txt"
  timeout 600 "$PLAY" "$EBOOT" "$S" "$PP/assets" 1200 "wav=$W/$1.wav" > "$W/$1.out" 2>&1
  local rc=$? ok=1
  [ $rc -eq 0 ] || { echo "FAIL $1: psp_play exit $rc"; ok=0; }
  while read -r key value; do
    got=$(awk -v k="$key" '$1 == k { $1 = ""; sub(/^ /, ""); print; exit }' "$S/at3play.txt" 2>/dev/null)
    [ "$got" = "$value" ] || { echo "FAIL $1: $key is '$got', expected '$value'"; ok=0; }
  done <<< "$4"
  if grep 'runtime error' "$W/$1.out" | grep -v 'Common/StringUtils.h:' | grep -q .; then
    echo "FAIL $1: UBSan report"; grep 'runtime error' "$W/$1.out" | grep -v 'Common/StringUtils.h:' | head -3; ok=0
  fi
  python3 -I - "$W/$1.wav" "$5" <<'EOF' || ok=0
import struct, sys
d = open(sys.argv[1], 'rb').read()[44:]
s = struct.unpack('<%dh' % (len(d) // 2), d[:len(d) // 2 * 2])
nz = [i for i in range(0, len(s) - 1, 2) if s[i] or s[i + 1]]
if not nz: print('FAIL: silent'); sys.exit(1)
a, b = nz[0], nz[-1]
def freq(ch):   # rising zero crossings, interpolated, skipping 0.1 s at both ends
    x = s[a + ch + 2 * 4410:b + ch - 2 * 4410:2]
    up = [i + x[i] / (x[i] - x[i + 1]) for i in range(len(x) - 1) if x[i] < 0 <= x[i + 1]]
    return (len(up) - 1) * 44100 / (up[-1] - up[0]) if len(up) > 2 else 0
left, right, tol = freq(0), freq(1), float(sys.argv[2])
print(f'  sound: left {left:.1f} Hz, right {right:.1f} Hz')
if abs(left - 440) > tol or abs(right - 1000) > tol: print(f'FAIL: not 440 / 1000 Hz within {tol}'); sys.exit(1)
EOF
  [ $ok -eq 1 ] && echo "OK $1" || status=1
}
check atrac3 "$T3" 0 "bitrate 132
channels 2
maxsample 1024
endsample 179199
loopstart -1
loopend -1
samples 178107
end 1
done 1" 0.5
check atrac3plus "$T3P" 0 "bitrate 353
channels 2
maxsample 2048
endsample 178175
samples 177808
end 1
done 1" 0.5
# (the loop seam jumps the tone's phase, so the measured frequency is less exact)
check atrac3_loop2 "$W/tone_loop.at3" 2 "setloopnum 2 0
bitrate 132
loopstart 43076
loopend 87175
samples 267945
end 1
done 1" 1.0
exit $status
