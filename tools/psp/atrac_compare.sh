#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Compares RecompArch's ATRAC decode (psp_atrac_test: PPSSPP's AtracTrack + at3_standalone, the sceAtrac path)
# with FFmpeg's own decode of the same file, and throws damaged copies at it.
#   tools/psp/atrac_compare.sh PSP_ATRAC_TEST FILE.at3[:FIRST_SAMPLE_OFFSET] [FILE2.at3[:OFFSET] ...]
# Use only files you made yourself (e.g. atracdenc on a generated tone); never game files.
# Per file:
#  - the first sample offset the header gives must be FIRST_SAMPLE_OFFSET, when given (atracdenc: 1024 ATRAC3, 0 ATRAC3+);
#  - the PCM must equal FFmpeg's to the byte (after FFmpeg's floats are turned into 16 bits the way PPSSPP's wrapper
#    does it), or be CLOSE (last-bit float differences between two FFmpeg versions only); anything else fails;
#  - fixed broken headers must be refused (exit 2): every length up to the end of the data chunk's header (under 72
#    bytes with PPSSPP's "too small" number and no message), 'data' or 'fmt ' tag renamed (no data chunk: that message),
#    block size 0, 3 channels. A data size far beyond the file is ACCEPTED (games stream a file in parts), never a crash;
#  - N_DAMAGED damaged copies (default 200; half of the cut ones end inside the first 256 bytes) must each decode or
#    be refused, never crash. UBSan reports stop the program (halt_on_error) unless UBSAN_OPTIONS says otherwise.
set -u
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}
T=$1; shift
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
ulimit -f 2000000
status=0
for arg in "$@"; do
  f=${arg%:*}; want=; [ "$f" != "$arg" ] && want=${arg##*:}
  "$T" "$f" "$W/ours.raw" > "$W/ours.txt" || { echo "FAIL $f: our decode exited $?"; cat "$W/ours.txt"; status=1; continue; }
  cat "$W/ours.txt"
  if [ -n "$want" ] && ! grep -q "first sample offset $want\$" "$W/ours.txt"; then
    echo "FAIL $f: first sample offset is not $want"; status=1
  fi
  # FFmpeg's decoders give floats. FFmpeg's own 16-bit output rounds them (x 32768, to nearest); PPSSPP's wrapper
  # (Core/HW/Atrac3Standalone.cpp clamp16) cuts them (x 32767, toward zero, +-1.0 and beyond = +-32767). So FFmpeg's
  # floats are turned into 16 bits the wrapper's way: then any difference is the decoder's, not the rounding's.
  ffmpeg -v fatal -i "$f" -f f32le -ac 2 "$W/ffmpeg.f32" -y || { echo "FAIL $f: ffmpeg"; status=1; continue; }
  python3 -I - "$W/ffmpeg.f32" "$W/ffmpeg.raw" <<'EOF'
import array, struct, sys
x = array.array('f', open(sys.argv[1], 'rb').read())
def clamp16(v):   # the float product x*32767 rounded to float (as C does it in float), then cut toward zero
    if v >= 1.0: return 32767
    if v <= -1.0: return -32767
    return int(struct.unpack('f', struct.pack('f', v * 32767.0))[0])
open(sys.argv[2], 'wb').write(array.array('h', map(clamp16, x)).tobytes())
EOF
  if cmp -s "$W/ours.raw" "$W/ffmpeg.raw"; then
    echo "EQUAL $f: $(stat -c %s "$W/ours.raw") bytes, bit for bit"
  else
    python3 -I - "$W/ours.raw" "$W/ffmpeg.raw" "$W/ffmpeg.f32" <<'EOF'
import sys, array
a, b = (array.array('h', open(p, 'rb').read()) for p in sys.argv[1:3])
x = array.array('f', open(sys.argv[3], 'rb').read())
n = min(len(a), len(b))
first = next((i for i in range(n) if a[i] != b[i]), None)
count = sum(a[i] != b[i] for i in range(n))
largest = max((abs(a[i] - b[i]) for i in range(n)), default=0)
# how far ours is from FFmpeg's float x 32767 (cutting toward zero alone gives less than 1.0)
off = max((abs(a[i] - x[i] * 32767) for i in range(min(n, len(x))) if abs(x[i]) < 1), default=0)
print(f"DIFFERENT: ours {len(a)*2} bytes, ffmpeg {len(b)*2} bytes; {count} of {n} samples differ, first at {first}; "
      f"largest difference {largest}; ours vs ffmpeg's float x 32767: at most {off:.4f}")
# Close enough: same length, at most 1 apart, in under 1 % of the samples: the floats of two FFmpeg versions differ in
# their last bits (likely cause: newer FFmpeg computes the inverse MDCT with libavutil/tx, at3_standalone keeps an older
# copy of the decoder), and cutting toward zero turns a last-bit difference into 1 now and then. More is a real difference.
if len(a) == len(b) and largest <= 1 and count * 100 < n:
    print("  CLOSE: equal but for last-bit float differences (1 at most, under 1 % of samples)")
    sys.exit(0)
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
sys.exit(1)
EOF
    [ $? -eq 0 ] || { echo "FAIL $f: not the same sound as FFmpeg's"; status=1; }
  fi
  # fixed broken headers: name, then what must happen (refused = exit 2; small = exit 2 with PPSSPP's "too small" number
  # and no message; nodata = exit 2 with "No data chunk found"; any = exit 0 or 2)
  rm -rf "$W/fixed"; mkdir "$W/fixed"
  python3 -I - "$f" "$W/fixed" <<'EOF'
import os, struct, sys
d = open(sys.argv[1], 'rb').read(); w = sys.argv[2]
at, chunks = 12, {}
while at + 8 <= len(d):
    tag, size = d[at:at + 4], struct.unpack('<I', d[at + 4:at + 8])[0]; chunks[tag] = at
    if tag == b'data': break
    at += 8 + size + (size & 1)
fmt, data = chunks[b'fmt '], chunks[b'data']
def put(name, want, b): open(os.path.join(w, f'{name}.{want}'), 'wb').write(b)
for n in range(0, data + 8): put(f'cut{n:04d}', 'small' if n < 72 else 'refused', d[:n])   # (up to the data header's end)
put('nodata', 'nodata', d[:data] + b'xata' + d[data + 4:])
put('nofmt', 'refused', d[:fmt] + b'fmx ' + d[fmt + 4:])
b = bytearray(d); b[fmt + 20:fmt + 22] = b'\0\0'; put('align0', 'refused', b)                  # (blockAlign)
b = bytearray(d); b[fmt + 10:fmt + 12] = struct.pack('<H', 3); put('chan3', 'refused', b)      # (channels)
b = bytearray(d); b[data + 4:data + 8] = struct.pack('<I', 0x7fffffff); put('hugedata', 'any', b)
EOF
  bad=0; count=0
  for c in "$W"/fixed/*; do
    name=$(basename "$c"); expect=${name##*.}; count=$((count + 1))
    "$T" "$c" "$W/fixed.raw" > "$W/fixed.txt" 2> "$W/fixed.err"; rc=$?
    ok=1
    case $expect in
      any) [ $rc -eq 0 ] || [ $rc -eq 2 ] || ok=0 ;;
      refused) [ $rc -eq 2 ] || ok=0 ;;
      small) [ $rc -eq 2 ] && [ "$(head -1 "$W/fixed.txt")" = "refused: 80630011 " ] || ok=0 ;;
      nodata) [ $rc -eq 2 ] && grep -q 'No data chunk found' "$W/fixed.txt" || ok=0 ;;
    esac
    if [ $ok -eq 0 ]; then
      echo "FAIL $f broken header $name: exit $rc, $(head -1 "$W/fixed.txt")"; grep -m3 -E 'ERROR|runtime error' "$W/fixed.err"; bad=1; status=1
    fi
  done
  [ $bad -eq 0 ] && echo "broken headers of $f: all $count as expected"
  # damaged copies: random bytes changed, cut short (half of them inside the first 256 bytes), size fields made huge
  for i in $(seq 1 "${N_DAMAGED:-200}"); do
    python3 -I - "$f" "$W/bad.at3" "$i" <<'EOF'
import sys, random
data = bytearray(open(sys.argv[1], 'rb').read()); r = random.Random(int(sys.argv[3]))
kind = r.randrange(3)
if kind == 0:
    for _ in range(r.randrange(1, 64)): data[r.randrange(len(data))] = r.randrange(256)
elif kind == 1:
    data = data[:r.randrange(min(len(data), 256)) if r.randrange(2) else r.randrange(len(data))]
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
