#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compares RecompArch's ATRAC decode (psp_atrac_test: PPSSPP's AtracTrack + at3_standalone, the sceAtrac path)
# with FFmpeg's own decode of the same file, and throws damaged copies at it.
#   tools/psp/atrac_compare.sh PSP_ATRAC_TEST FILE.at3 [FILE2.at3 ...]
# Use only files you made yourself (e.g. atracdenc on a generated tone); never game files.
# Prints per file: whether the PCM is equal to FFmpeg's to the byte, and if not, the first difference and the
# largest sample difference; then N_DAMAGED damaged copies (default 200) must each decode or be refused, never crash.
set -u
T=$1; shift
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
ulimit -f 2000000
status=0
for f in "$@"; do
  "$T" "$f" "$W/ours.raw" || { echo "FAIL $f: our decode exited $?"; status=1; continue; }
  ffmpeg -v error -i "$f" -f s16le -ac 2 "$W/ffmpeg.raw" -y || { echo "FAIL $f: ffmpeg"; status=1; continue; }
  if cmp -s "$W/ours.raw" "$W/ffmpeg.raw"; then
    echo "EQUAL $f: $(stat -c %s "$W/ours.raw") bytes, bit for bit"
  else
    python3 -I - "$W/ours.raw" "$W/ffmpeg.raw" <<'EOF'
import sys, array
a, b = (array.array('h', open(p, 'rb').read()) for p in sys.argv[1:3])
n = min(len(a), len(b))
first = next((i for i in range(n) if a[i] != b[i]), None)
print(f"DIFFERENT: ours {len(a)*2} bytes, ffmpeg {len(b)*2} bytes; first differing sample {first}; "
      f"largest difference over the common length {max((abs(a[i]-b[i]) for i in range(n)), default=0)}")
# does ours equal ffmpeg's shifted by a whole number of samples (a skipped start)?
for shift in range(0, 8192, 2):
    m = min(len(a), len(b) - shift)
    if m > 1000 and a[:m] == b[shift:shift + m]:
        print(f"  = ffmpeg's output from sample {shift//2} on (ffmpeg starts {shift//2} stereo samples earlier), {m//2} samples equal")
        break
    m = min(len(a) - shift, len(b))
    if m > 1000 and a[shift:shift + m] == b[:m]:
        print(f"  = ffmpeg's output with {shift//2} more stereo samples at our start, {m//2} samples equal")
        break
EOF
  fi
  # damaged copies: random bytes changed, cut short, size fields made huge
  for i in $(seq 1 "${N_DAMAGED:-200}"); do
    python3 -I - "$f" "$W/bad.at3" "$i" <<'EOF'
import sys, random
data = bytearray(open(sys.argv[1], 'rb').read()); r = random.Random(int(sys.argv[3]))
kind = r.randrange(3)
if kind == 0:
    for _ in range(r.randrange(1, 64)): data[r.randrange(len(data))] = r.randrange(256)
elif kind == 1:
    data = data[:r.randrange(len(data))]
else:
    at = r.randrange(0, min(len(data), 128) - 4); data[at:at + 4] = r.choice([b'\xff\xff\xff\x7f', b'\0\0\0\0', b'\xff\xff\xff\xff'])
open(sys.argv[2], 'wb').write(data)
EOF
    "$T" "$W/bad.at3" "$W/bad.raw" > /dev/null 2> "$W/bad.err"
    rc=$?
    if [ $rc -ne 0 ] && [ $rc -ne 2 ]; then echo "FAIL $f damaged copy $i: exit $rc"; head -5 "$W/bad.err"; status=1; fi
  done
  echo "damaged copies of $f: done"
done
exit $status
