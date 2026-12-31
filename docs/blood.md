# The lifters in Blood

A lifter turns a game's machine code into C++. RecompArch's are written in Python. The slow part of several of them also exists in
[Blood](https://github.com/anomalyco/blood), as one small program, `tools/blood/recomparch-lift`: it does the same work many times
faster and writes **exactly the same C++, byte for byte**.

The Python lifters stay. They say what is right, and they do the work when the program is missing, fails, or hands a function back.
The program holds the hashes of the Python files it was made for: once one of them changed, it isn't used until it is built again. Its
results end with their length, so one that was cut off is never taken.

| Lifter | Python (the reference) | Blood | Bridge |
|---|---|---|---|
| GameCube, Wii, Wii U: finding the functions | `tools/analyze.py` | `tools/blood/find.blood` | `tools/blood_find.py` |
| GameCube, Wii, Wii U: translating them | `tools/recomp.py`, `tools/cafe_recomp.py` | the other files in `tools/blood/` | `tools/blood_lift.py` |
| Dreamcast, Saturn: finding the functions and writing them | `tools/superh/flow.py`, `tools/superh/cgen.py` (`cost='exact'` only), `Piece` in `tools/saturn_sh2.py` | `tools/blood/superh/` | `tools/blood_superh.py` |
| PlayStation 3: finding the functions and writing them | `tools/ps3/ppu_translate.py` | `tools/blood/ps3/` | `tools/blood_ps3.py` |
| PlayStation, PlayStation 2, PSP: finding the functions and writing them; Nintendo 64: finding them (its writer stays in Python) | `tools/mips/` | `tools/blood/mips/` | `tools/blood_mips.py` |
| Game Boy Advance, 3DS, Vita: finding the functions and writing them | `tools/arm/` | `tools/blood/arm/` | `tools/blood_arm.py` |
| DS: finding the functions and writing them, all of a game in one run | `tools/nds_recomp.py`, `tools/arm/` | `tools/blood/arm/nds.blood` and the others there | `tools/blood_nds.py` |
| Game Boy Advance: the whole cartridge in one run, from its bytes to its files | `tools/gameboy/gba_recomp.py`, `tools/arm/` | `tools/blood/arm/cartridge.blood` | `tools/blood_gba.py` |
| GameCube, Wii: recognising the console's own library (who refers to whom, fingerprints, exact shapes) | `tools/native_layers.py`, `tools/sdk_find.py`, `tools/sdk_libs.py` | `tools/blood/library.blood` | `tools/blood_library.py` |
| GameCube, Wii: what of the code is recompiled (the coverage report) | `tools/coverage.py` | `tools/blood/coverage.blood` | `tools/blood_coverage.py` |

Not in Blood, so as slow as before: the vector units of the PlayStation 2, the DSP programs, and the consoles whose games are small
enough that it makes no difference.

## Switches

- `RECOMP_BLOOD=0`: Python does everything.
- `RECOMP_BLOOD=check`: everything is done both ways, and the build stops at the first difference, or when there is
  no program.
- `RECOMP_BLOOD_EXE=<file>`: another program.

## Building it

`python tools/build_lifter.py` builds it for this system, with one fixed Blood release (version and SHA-256 are in that script). Every
package has it (`tools/stage_build_kit.py`; `RECOMP_WITHOUT_BLOOD=1` leaves it out). A development build works without it, only slower.

## Changing a lifter

1. Change the Python lifter first, with its tests. Until the Blood one follows, `tools/tests/test_blood_lifters.py` fails.
2. Make the same change in `tools/blood/`. Tables made from the Python ones are made again: `python tools/blood/gen_tables.py --help`.
3. For a mistake that is mended in `tools/blood/` alone, raise `REVISION` in `tools/blood_run.py`: then games saved before are built again.
4. `python tools/build_lifter.py --test` compares both on made-up programs. If it can't notice a mistake in the new part, add a case to
   the `test_same*.py` concerned that does.

## A newer Blood

Blood is young: each release may break older code, and its memory checks have known gaps. So its version only changes on purpose:

1. `BLOOD_VERSION` and `ARCHIVES` in `tools/build_lifter.py`, from the release's `SHA256SUMS.txt`.
2. `python tools/build_lifter.py --test` on every system.
3. Build games with `RECOMP_BLOOD=check`, as before every release.
