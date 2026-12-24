#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Checks RecompArch's own sceAudiocodec (families/psp/audiocodec*.cpp, clean-room unit A) and FAILS on any wrong answer.
#   tools/psp/audiocodec_check.sh TEST ATRAC_TEST PSP_PLAY PPSSPP_DIR WORK AT3_384 AT3_192 AT3PLUS [EBOOT.PBP]
# TEST        built psp_audiocodec_test; ATRAC_TEST built psp_atrac_test (the same decoders, fed straight from the file)
# PSP_PLAY    built psp_play; PPSSPP_DIR the fetched PPSSPP source (its assets/ = psp_play's DATA)
# WORK        work folder (cleared first)
# AT3_*       our own atracdenc files (440 Hz left, 1 kHz right): ATRAC3 384- and 192-byte frames, ATRAC3+ (PSP fmt chunk)
# EBOOT.PBP   tools/tests/psp/acodecplay already built; without it, it is built with podman and the pspdev image
# Environment: ATRACDENC=path makes one more ATRAC3 file with the same sound on both sides (identical frame halves: the
# known risk of our frame-size rule; reported, not failed). AAC needs psp_audiocodec_test built with RECOMP_PSP_SYSTEM_AAC;
# without it, AAC must be refused (that is checked instead). FFmpeg makes the MP3/AAC files from generated tones.
# Cases: selftest (call order, errors, save/restore); ATRAC3 384/192 and ATRAC3+ through the block = psp_atrac_test's PCM bit
# for bit; 50 silent 304-byte ATRAC3 frames made by the test (every answer 0, word 7 = 304, all-zero PCM, directly and
# through psp_play); ATRAC3 streams started at every frame, their first frame damaged or not; MP3 (MPEG-1 stereo, MPEG-2 mono 22.05 kHz) and AAC (ADTS, raw) sound 440/1000 Hz; damaged input (fuzz);
# the PSP test program through psp_play's game-facing table = the same PCM as the direct calls.
set -u
[ $# -ge 8 ] || { sed -n '3,17p' "$0"; exit 1; }
T=$1 AT=$2 PLAY=$3 PP=$4 W=$5 A384=$6 A192=$7 APLUS=$8 EBOOT=${9:-}
HERE=$(cd "$(dirname "$0")" && pwd)
ulimit -f 2000000
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:use_sigaltstack=0} UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}
rm -rf "$W"; mkdir -p "$W"
status=0
fail() { echo "FAIL: $*"; status=1; }

# --- our MP3/AAC test files (FFmpeg's sine generator, never game sound)
ff() { ffmpeg -nostdin -hide_banner -loglevel error -y "$@"; }
ff -f lavfi -i sine=frequency=440:duration=4 -f lavfi -i sine=frequency=1000:duration=4 -filter_complex amerge=inputs=2 \
  -ar 44100 -c:a libmp3lame -b:a 128k "$W/tone.mp3" || fail "no MP3 encoder"
ff -f lavfi -i sine=frequency=440:duration=4 -ar 22050 -ac 1 -c:a libmp3lame -b:a 48k "$W/tone22_mono.mp3" || fail "no MP3 encoder"
ff -f lavfi -i sine=frequency=440:duration=4 -f lavfi -i sine=frequency=1000:duration=4 -filter_complex amerge=inputs=2 \
  -ar 44100 -c:a aac -b:a 128k -f adts "$W/tone.aac" || fail "no AAC encoder"

# frequency of each side of 16-bit stereo PCM (rising zero crossings, 0.1 s skipped at both ends)
freq() {   # file left_hz right_hz tolerance
  python3 -I - "$@" <<'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read()
s = struct.unpack('<%dh' % (len(d) // 2), d[:len(d) // 2 * 2])
nz = [i for i in range(0, len(s) - 1, 2) if s[i] or s[i + 1]]
if len(nz) < 20000: print('  silent or too short'); sys.exit(1)
a, b = nz[0], nz[-1]
def f(ch):
    x = s[a + ch + 2 * 4410:b + ch - 2 * 4410:2]
    up = [i + x[i] / (x[i] - x[i + 1]) for i in range(len(x) - 1) if x[i] < 0 <= x[i + 1]]
    return (len(up) - 1) * float(sys.argv[5] if len(sys.argv) > 5 else 44100) / (up[-1] - up[0]) if len(up) > 2 else 0
l, r, tol = f(0), f(1), float(sys.argv[4])
print(f'  sound: left {l:.1f} Hz, right {r:.1f} Hz')
sys.exit(0 if abs(l - float(sys.argv[2])) <= tol and abs(r - float(sys.argv[3])) <= tol else 1)
EOF
}

echo "== selftest"
"$T" selftest "$A384" "$A192" "$APLUS" "$W/tone.mp3" "$W/tone22_mono.mp3" "$W/tone.aac" > "$W/selftest.txt" 2>&1 || { fail "selftest"; cat "$W/selftest.txt"; }
tail -1 "$W/selftest.txt"
"$T" info "$APLUS" || fail "ATRAC3+ word 10 does not give the file's frame size"

echo "== ATRAC through the block = the same decoder straight from the file"
same() {   # name kind file
  "$T" decode "$2" "$3" "$W/$1.raw" > "$W/$1.txt" 2>&1 || { fail "$1 decode"; cat "$W/$1.txt"; return; }
  "$AT" "$3" "$W/$1_ref.raw" > /dev/null 2>&1 || { fail "$1 reference"; return; }
  if cmp -s "$W/$1.raw" "$W/$1_ref.raw"; then echo "EQUAL $1 ($(stat -c %s "$W/$1.raw") bytes) $(grep -o 'frame_size.*' "$W/$1.txt")"
  else fail "$1 differs from psp_atrac_test"; cmp "$W/$1.raw" "$W/$1_ref.raw" | head -2; fi
}
same atrac3_384 at3 "$A384"
grep -q 'frame_size 384 word7 384' "$W/atrac3_384.txt" || fail "384: frame size / word 7"
same atrac3_192 at3 "$A192"
grep -q 'frame_size 192 word7 192' "$W/atrac3_192.txt" || fail "192: frame size / word 7"
same atrac3plus at3plus "$APLUS"
freq "$W/atrac3_384.raw" 440 1000 0.5 || fail "ATRAC3 sound"

echo "== ATRAC3: a stream started at every frame, clean and with a damaged first frame, comes right"
starts() {   # name file
  "$T" starts "$2" > "$W/starts_$1.txt" 2>&1 || fail "starts $1"
  cat "$W/starts_$1.txt"
}
starts 384 "$A384"
starts 192 "$A192"

echo "== ATRAC3 304-byte frames: 50 silent frames made by the test (word 10 = 6), no encoder makes 304"
# every Decode must answer 0 with word 7 = 304, and the PCM must be exactly 50 x 4096 zero bytes
"$T" decode silent304 - "$W/silent304.raw" > "$W/silent304.txt" 2>&1 || { fail "silent304 decode"; cat "$W/silent304.txt"; }
grep -q 'frames 50 decoded 50 bad 0 pcm_bytes 204800 frame_size 304 word7 304' "$W/silent304.txt" \
  || fail "silent304: $(grep -o 'frames.*' "$W/silent304.txt")"
if [ "$(stat -c %s "$W/silent304.raw" 2>/dev/null)" = 204800 ] && cmp -s -n 204800 "$W/silent304.raw" /dev/zero; then
  echo "SILENT silent304 (204800 zero bytes, frame_size 304 word7 304)"
else fail "silent304: PCM is not 204800 zero bytes"; fi
if [ -n "${ATRACDENC:-}" ] && [ -x "$ATRACDENC" ]; then
  ff -f lavfi -i sine=frequency=440:duration=4 -ac 2 -ar 44100 "$W/both440.wav"
  "$ATRACDENC" -e atrac3 -i "$W/both440.wav" -o "$W/both440.at3" > /dev/null 2>&1
  "$T" decode at3 "$W/both440.at3" "$W/both.raw" > "$W/both.txt" 2>&1
  "$AT" "$W/both440.at3" "$W/both_ref.raw" > /dev/null 2>&1
  if cmp -s "$W/both.raw" "$W/both_ref.raw"; then echo "EQUAL atrac3_384_same_sides (identical halves handled) $(grep -o 'frame_size.*' "$W/both.txt")"
  else echo "RISK atrac3_384_same_sides: differs from psp_atrac_test ($(grep -o 'frame_size.*' "$W/both.txt")): our frame-size rule guessed 192"; fi
  starts same_sides "$W/both440.at3"
fi

echo "== MP3 / AAC"
"$T" decode mp3 "$W/tone.mp3" "$W/mp3.raw" > "$W/mp3.txt" 2>&1 || { fail "mp3 decode"; cat "$W/mp3.txt"; }
grep -o 'frames.*bad 0' "$W/mp3.txt" || fail "mp3 frames"
freq "$W/mp3.raw" 440 1000 0.5 || fail "MP3 sound"
"$T" decode mp3 "$W/tone22_mono.mp3" "$W/mp3m.raw" > "$W/mp3m.txt" 2>&1 || { fail "mpeg-2 mono decode"; cat "$W/mp3m.txt"; }
grep -o 'frames.*bad 0' "$W/mp3m.txt" || fail "mpeg-2 frames"
freq "$W/mp3m.raw" 440 440 0.5 22050 || fail "MPEG-2 mono sound (both sides 440 Hz)"
if "$T" decode aac "$W/tone.aac" "$W/aac.raw" > "$W/aac.txt" 2>&1; then
  grep -o 'frames.*bad 0' "$W/aac.txt" || fail "aac frames"
  freq "$W/aac.raw" 440 1000 0.5 || fail "AAC sound"
  "$T" decode aacraw "$W/tone.aac" "$W/aacraw.raw" > "$W/aacraw.txt" 2>&1 || fail "raw AAC decode"
  cmp -s "$W/aac.raw" "$W/aacraw.raw" && echo "EQUAL aac with and without ADTS headers" || fail "raw AAC differs from ADTS AAC"
  AAC=1
else
  grep -q 'checkneedmem -2' "$W/aac.txt" && echo "AAC refused (built without RECOMP_PSP_SYSTEM_AAC)" || { fail "AAC neither works nor is refused"; cat "$W/aac.txt"; }
  AAC=0
fi

echo "== damaged input"
FUZZ_SET=("at3 $A384" "at3 $A192" "at3plus $APLUS" "mp3 $W/tone.mp3" "mp3 $W/tone22_mono.mp3")
[ "$AAC" = 1 ] && FUZZ_SET+=("aac $W/tone.aac")
for k in "${FUZZ_SET[@]}"; do
  # (the fuzz's own exit status is tested, so a sanitizer abort fails the check; rev-204h)
  "$T" fuzz $k ${N_FUZZ:-300} 7 > "$W/fuzz.txt" 2>&1 || { fail "fuzz $k"; tail -20 "$W/fuzz.txt"; }
  tail -1 "$W/fuzz.txt"
done

echo "== the PSP test program through psp_play (the game-facing table)"
if [ -z "$EBOOT" ]; then
  mkdir -p "$W/src"; cp "$HERE/../tests/psp/acodecplay/acodecplay.c" "$HERE/../tests/psp/acodecplay/Makefile" "$W/src/"
  podman run --rm --network none -v "$W/src:/src" -w /src docker.io/pspdev/pspdev:latest make > "$W/make.log" 2>&1 \
    || { fail "acodecplay didn't build"; tail -20 "$W/make.log"; exit 1; }
  EBOOT=$W/src/EBOOT.PBP
fi
play() {   # name kind file expected_raw
  local S="$W/ms_$1"; mkdir -p "$S"
  "$T" pack "$2" "$3" "$S/frames.bin" > /dev/null || { fail "$1 pack"; return; }
  # (UBSan reports recover here and are judged below: one known report from the PSP family's file system,
  # Common/StringUtils.h with a null pointer from sceIoDopen, has nothing to do with this library; at3play_check.sh does the same)
  UBSAN_OPTIONS=halt_on_error=0:print_stacktrace=1 timeout 600 "$PLAY" "$EBOOT" "$S" "$PP/assets" 1200 > "$W/play_$1.out" 2>&1 \
    || fail "$1: psp_play exit $?"
  grep -q '^done 1' "$S/acodec.txt" 2>/dev/null || { fail "$1: program didn't finish"; tail -5 "$W/play_$1.out"; return; }
  for want in "release_first 0" "checkneedmem 0" "getedram 0" "init 0" "bad 0" "release 0" "decode_after_release_negative 1"; do
    grep -qx "$want" "$S/acodec.txt" || fail "$1: '$want' missing ($(tr '\n' ' ' < "$S/acodec.txt"))"
  done
  if grep 'runtime error' "$W/play_$1.out" | grep -v 'Common/StringUtils.h:' | grep -q .; then fail "$1: UBSan report"; fi
  cmp -s "$S/pcm.raw" "$4" && echo "EQUAL psp_play $1 ($(grep -E '^(decoded|word7)' "$S/acodec.txt" | tr '\n' ' '))" || fail "$1: PSP program's PCM differs"
}
play atrac3_384 at3 "$A384" "$W/atrac3_384.raw"
play atrac3_192 at3 "$A192" "$W/atrac3_192.raw"
play atrac3plus at3plus "$APLUS" "$W/atrac3plus.raw"
play mp3 mp3 "$W/tone.mp3" "$W/mp3.raw"
grep -qx 'word7 384' "$W/ms_atrac3_384/acodec.txt" || fail "psp_play: word 7 after an ATRAC3 Decode"
# 304: the PSP program prints "dec FRAME ANSWER WORD7" after each Decode: all 50 must answer 0 with word 7 = 304, and its
# PCM must equal the direct decode, which is 204,800 zero bytes (checked above)
play silent304 silent304 - "$W/silent304.raw"
D304=$W/ms_silent304/acodec.txt
if [ "$(grep -c '^dec ' "$D304" 2>/dev/null)" = 50 ] && ! grep '^dec ' "$D304" | grep -qv '^dec [0-9]* 0 304$'; then
  echo "PSP silent304: 50 Decodes answered 0, word 7 = 304"
else fail "psp_play silent304: Decode answers / word 7: $(grep '^dec ' "$D304" 2>/dev/null | grep -v ' 0 304$' | head -3 | tr '\n' ' ')"; fi
exit $status
