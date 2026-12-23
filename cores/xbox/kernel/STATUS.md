# RecompArch's own kernel functions for the original Xbox

Made by `python tools/tests/test_xbox_kernel.py --write` from `xk_seam.c`, `xk_numbers.c` and the
groups' tables; a tools test fails when it is out of date. How the choice works: `xk_seam.h`.

The console's kernel has 371 exports, 337 of them functions. RecompArch has 0 of its own;
0 are used by default. All others are xboxrecomp's.

These change over only together:

- SHA-1 (one context): 335, 336, 337
- ending and restarting (one list, one page): 47, 49, 164, 360
- memory (one book of pages): 15, 17, 23, 165, 166, 168, 171, 173, 175, 176, 178, 179, 180, 181, 182, 184, 199, 217
- files (one record per open file): 67, 69, 190, 196, 198, 200, 202, 203, 207, 211, 215, 218, 219, 226, 236, 327, 328
- threads and interrupts (one scheduler): 44, 97, 98, 99, 100, 107, 109, 113, 119, 124, 129, 137, 143, 144, 145, 149, 150, 153, 158, 159, 160, 161, 189, 193, 205, 222, 224, 225, 231, 233, 234, 238, 255, 258, 277, 291, 294
