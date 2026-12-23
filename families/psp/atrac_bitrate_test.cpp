// SPDX-License-Identifier: GPL-3.0-or-later
// RecompArch: checks families/psp/atrac_bitrate.h against a second, plainly written calculation (floating point),
// for every frame size a RIFF header can state (1..65535 bytes) and both ATRAC codecs.
// Usage: psp_atrac_bitrate_test            -> checks, prints "OK" (exit 0) or each mismatch (exit 1)
//        psp_atrac_bitrate_test CODEC BPF  -> prints "kbps bits_per_second" for one stream (CODEC 0x1000 / 0x1001),
//                                             used by tools/psp/atrac_bitrate_check.sh to compare with FFmpeg
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "atrac_bitrate.h"

int main(int argc, char **argv) {
	if (argc == 3) {     // one stream: what we report
		const int codec = static_cast<int>(std::strtol(argv[1], nullptr, 0));
		const int bpf = static_cast<int>(std::strtol(argv[2], nullptr, 0));
		std::printf("%d %lld\n", recomp_atrac_bitrate(codec, bpf), recomp_atrac_bits_per_second(codec, bpf));
		return 0;
	}
	int bad = 0;
	const int codecs[2] = {recomp_atrac::kCodecAtrac3, recomp_atrac::kCodecAtrac3Plus};
	for (int codec : codecs) {
		const double samples = codec == recomp_atrac::kCodecAtrac3 ? 1024.0 : 2048.0;
		int previous = 0;
		for (int bpf = 1; bpf <= 65535; bpf++) {
			const double exact = bpf * 8.0 * 44100.0 / samples;      // bits a second
			const int kbps = recomp_atrac_bitrate(codec, bpf);
			const long long bps = recomp_atrac_bits_per_second(codec, bpf);
			// nearest, half up: |kbps*1000 - exact| <= 500, and exactly 500 only rounds up
			const double off = kbps * 1000.0 - exact;
			const bool kbpsOk = std::fabs(off) < 500.0 || off == 500.0;
			const bool bpsOk = std::fabs(bps - exact) < 0.5 || bps - exact == 0.5;
			if (!kbpsOk || !bpsOk || kbps < previous) {     // (a larger frame never gives a lower rate)
				if (bad++ < 10)
					std::printf("MISMATCH codec 0x%x bpf %d: kbps %d bps %lld exact %.3f\n", codec, bpf, kbps, bps, exact);
			}
			previous = kbps;
		}
	}
	// Not ATRAC (MP3, AAC, unknown) or no frame size: 0, never a made-up rate
	const int others[4] = {0x1002, 0x1003, 0, -1};
	for (int codec : others)
		if (recomp_atrac_bitrate(codec, 384) != 0 || recomp_atrac_bits_per_second(codec, 384) != 0) {
			std::printf("MISMATCH codec 0x%x gives a rate\n", codec);
			bad++;
		}
	if (recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3, 0) != 0 || recomp_atrac_bitrate(recomp_atrac::kCodecAtrac3Plus, -1) != 0) {
		std::printf("MISMATCH frame size 0 / negative gives a rate\n");
		bad++;
	}
	std::printf(bad ? "FAILED: %d mismatches\n" : "OK\n", bad);
	return bad ? 1 : 0;
}
