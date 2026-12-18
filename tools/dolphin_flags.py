#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Makes the table of what each GameCube/Wii game needs beyond the defaults, from Dolphin's
per-game settings: runtime/dolphin_game_flags.inc (included by runtime/dolphin_flags.cpp).

  python tools/dolphin_flags.py <Dolphin's Data/Sys/GameSettings> --commit <sha>
                                [--out runtime/dolphin_game_flags.inc]
  python tools/dolphin_flags.py --help

Dolphin keeps an .ini per game ID in Data/Sys/GameSettings, listing what a game needs that
Dolphin doesn't do by default: real MMU emulation, single-core (CPU and GPU in step), the
FPRF flags, LLE audio, EFB copies written back to RAM, and so on. Those are the same
hardware corners this runtime can trip on, so the runtime looks its game up at start-up
(runtime/dolphin_flags.cpp): it logs what the game needs (so every crash report says it)
and acts on what it can (single-core: graphics on the CPU thread).

Only the settings below go into the table, as two bit masks per file: which settings the
file sets, and which of those are a "need". Files are named like Dolphin names them: the
first letter of the game ID, its first three characters, or the whole ID; the runtime
layers them the same way (later ones override earlier ones).

It also writes runtime/dolphin_game_values.inc (--values): the settings that hold a value
rather than an on/off need, per file like the flags (VALUES below: the colour of a vertex
without one, MissingColorValue).

It also writes tools/data/dolphin_options.json (--options): the patches and Gecko codes a file
offers that Dolphin leaves off (16:9 widescreen, 60 FPS...), which RecompArch offers as game
options for any game (tools/stage.py dolphin_options).

It also writes tools/data/dolphin_patches.json (--patches): the memory patches Dolphin turns
on by default for a game ([OnFrame] patches named in [OnFrame_Enabled]), per file like the
flags, plus the few Dolphin leaves off that RecompArch turns on (ALSO_ON below). Most are
fixes for the game itself (The Hulk's frame-rate limiter, without which it runs uncapped).
tools/stage.py applies them before recompiling (as Gecko writes, so writes
into the code are baked in).

Dolphin is GPL-2.0-or-later; the table is used here under GPL-2.0-or-later, this project's licence.
Remake it when updating to a newer Dolphin (sparse-checkout Data/Sys/GameSettings).
"""
import argparse
import json
import os
import re
import sys

# (bit name, section, key, value meaning "needs it", what it means) - keep in step with
# runtime/dolphin_flags.h
FLAGS = [
    ('DF_SINGLE_CORE', 'Core', 'CPUThread', 'false', 'CPU and GPU in step (single core)'),
    ('DF_MMU', 'Core', 'MMU', 'true', 'real MMU page faults'),
    ('DF_FPRF', 'Core', 'FPRF', 'true', 'FPRF result flags'),
    ('DF_DSP_LLE', 'Core', 'DSPHLE', 'false', 'LLE audio (unusual DSP ucode)'),
    ('DF_DIV_BY_ZERO', 'Core', 'DivByZeroExceptions', 'true', 'floating-point divide-by-zero exceptions'),
    ('DF_ACCURATE_NANS', 'Core', 'AccurateNaNs', 'true', 'exact NaN results'),
    ('DF_NO_IDLE_SKIP', 'Core', 'SyncOnSkipIdle', 'false', 'no GPU sync while idle (ours never syncs there)'),
    ('DF_PAGETABLE_CHANGES', 'Core', 'PageTableFastmem', 'false', 'page table changes at run time'),
    ('DF_EFB_ACCESS', 'Video_Hacks', 'EFBAccessEnable', 'true', 'CPU reads/writes EFB pixels'),
    ('DF_EFB_COPY_TO_RAM', 'Video_Hacks', 'EFBToTextureEnable', 'false', 'EFB copies written to RAM'),
    ('DF_XFB_TO_RAM', 'Video_Hacks', 'XFBToTextureEnable', 'false', 'XFB written to RAM'),
    ('DF_NO_DEFER_EFB_COPIES', 'Video_Hacks', 'DeferEFBCopies', 'false', 'EFB copies in RAM at once'),
    ('DF_EFB_FORMAT_CHANGES', 'Video_Hacks', 'EFBEmulateFormatChanges', 'true', 'EFB pixel format changes'),
    ('DF_BBOX', 'Video_Hacks', 'BBoxEnable', 'true', 'bounding box'),
    ('DF_PERF_QUERIES', 'Video', 'PerfQueriesEnable', 'true', 'PE performance counters'),
    ('DF_ARBITRARY_MIPMAPS', 'Video_Enhancements', 'ArbitraryMipmapDetection', 'true', 'mipmaps drawn by hand (detected)'),
    ('DF_NO_SCALED_EFB_COPY', 'Video_Hacks', 'EFBScaledCopy', 'false', 'EFB copies at native resolution'),
    ('DF_VERTEX_ROUNDING', 'Video_Hacks', 'VertexRounding', 'true', '2D vertices on whole native pixels'),
    ('DF_NO_FORCED_FILTERING', 'Video_Enhancements', 'ForceTextureFiltering', '0', 'no forced texture filtering'),
    ('DF_LOW_DCBZ', 'Core', 'LowDCBZHack', 'true', 'no dcbz into low MEM1'),
    ('DF_PAL60', 'Core', 'PAL60', 'true', 'PAL60 (60 Hz) on a PAL Wii'),
    ('DF_NO_PROGRESSIVE', 'Core', 'ProgressiveScan', 'false', 'no progressive scan'),
    ('DF_NO_FAST_DEPTH', 'Video_Settings', 'FastDepthCalc', 'false', 'exact depth per pixel'),
    ('DF_NO_FAST_TEXTURE_SAMPLING', 'Video_Hacks', 'FastTextureSampling', 'false', 'exact texture sampling'),
    ('DF_NO_IMMEDIATE_XFB', 'Video_Hacks', 'ImmediateXFBEnable', 'false', 'frames shown as the VI scans them out'),
    ('DF_LATE_XFB_OUTPUT', 'Video_Hacks', 'EarlyXFBOutput', 'false', 'each field shown at the end of its lines'),
    ('DF_CAP_IMMEDIATE_XFB', 'Video_Hacks', 'CapImmediateXFB', 'true', 'no more than one frame a field'),
    ('DF_NO_PIXEL_LIGHTING', 'Video_Settings', 'EnablePixelLighting', 'false', 'no per-pixel lighting'),
    ('DF_STEREO_MONO_DEPTH', 'Video_Stereoscopy', 'StereoEFBMonoDepth', 'true', 'depth copies from one eye (3D)'),
]

# Settings RecompArch has nothing to do with (Dolphin's own JIT, its user interface, input
# devices it emulates differently, enhancements a player picks): the report of settings left
# out (--unused) doesn't list them. Everything else Dolphin's files set that isn't in FLAGS or
# VALUES is listed there, so a setting that matters can't be dropped without anyone noticing
# (Star Wars Rogue Squadron II's "ImmediateXFBEnable = False" was, until Dec 8 2026).
IGNORED = {
    ('Core', 'EnableJIT'), ('Core', 'JITFollowBranch'), ('Core', 'CPUCore'),
    ('Video_Stereoscopy', 'StereoConvergenceMinimum'), ('Controls', 'PadType0'), ('Controls', 'PadType1'),
    ('Controls', 'PadType2'), ('Controls', 'PadType3'), ('Controls', 'WiimoteSource0'), ('Controls', 'WiimoteSource1'),
    ('Controls', 'WiimoteSource2'), ('Controls', 'WiimoteSource3'), ('Controls', 'WiimoteSourceBB'),
    # (looked at Dec 8 2026, against Dolphin 44f6a70:)
    # parts of Dolphin a recompiler doesn't have: its DSP JIT, instruction cache emulation, the
    # GameCube BIOS boot, its disc read timing
    ('DSP', 'EnableJIT'), ('Core', 'DisableICache'), ('Core', 'HLE_BS2'), ('Core', 'FastDiscSpeed'),
    # a faster CPU: the recompiled code already runs as fast as the PC can, in real time
    ('Core', 'OverclockEnable'), ('Core', 'Overclock'),
    # culling on the CPU: a speed setting of Dolphin's vertex loader
    ('Video_Settings', 'CPUCull'),
    # RGBA6 is always rendered with 6 bits a channel and dithered, as ForceTrueColor = False does
    ('Video_Enhancements', 'ForceTrueColor'),
    # the files only set Dolphin's default (no VI skipping)
    ('Video_Hacks', 'VISkip'),
    # EFB peeks read the whole EFB once a frame: no tiles, nothing to invalidate per draw
    ('Video_Hacks', 'EFBAccessTileSize'), ('Video_Hacks', 'EFBAccessDeferInvalidation'),
    # real Wii Remotes give the game their latest sample at each read (input/wiimote_real.cpp),
    # not Dolphin's passed-through reports, so there are no reports to repeat up to 200 Hz
    ('Core', 'RealWiiRemoteRepeatReports'),
    # Dolphin features RecompArch doesn't have: the Game Boy Player (HSP), the widescreen guess
    # (the game's own aspect ratio is used), save states
    ('Core', 'HSPDevice'),
    ('Video_Settings', 'WidescreenHeuristicStandardRatio'), ('Video_Settings', 'WidescreenHeuristicWidescreenRatio'),
    ('Video_Settings', 'WidescreenHeuristicAspectRatioSlop'), ('Video_Settings', 'SaveTextureCacheToState'),
}


# (value name, section, key, what it is) - keep in step with runtime/dolphin_flags.h DV_*
VALUES = [
    ('DV_MISSING_COLOR', 'Video_Hacks', 'MissingColorValue', 'colour of a vertex without one (RGBA)'),
    ('DV_MEMCARD_SIZE', 'Core', 'MemoryCardSize', 'memory card size: 4 Mbit << value'),
    ('DV_SUGGESTED_ASPECT', 'Video_Settings', 'SuggestedAspectRatio', 'the shape the game is made for (2: 4:3)'),
    ('DV_STEREO_CONVERGENCE', 'Video_Stereoscopy', 'StereoConvergence', 'stereoscopic 3D convergence for the game'),
    ('DV_MSAA', 'Video_Settings', 'MSAA', 'anti-aliasing samples at most (0 or 1: none)'),
    ('DV_EFB_CLEAR_BYTE', 'Video_Hacks', 'EFBToTextureClearByte', 'byte left in RAM by an EFB copy kept on the GPU'),
    ('DV_MAX_ANISOTROPY', 'Video_Enhancements', 'MaxAnisotropy', 'anisotropic filtering (-1: the game\'s own)'),
    ('DV_TEX_SAMPLES', 'Video_Settings', 'SafeTextureCacheColorSamples',
     'texture words checked on a load after the frame\'s first (0: every byte)'),
]


def read_settings(path):
    """{(section, key): value} of one .ini (values lower-cased)."""
    out, sec = {}, ''
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            m = re.match(r'^\s*\[(.+)\]\s*$', line)
            if m:
                sec = m.group(1)
                continue
            m = re.match(r'^\s*([A-Za-z0-9_]+)\s*=\s*(\S*)', line)
            if m:
                out[(sec, m.group(1))] = m.group(2).lower()
    return out


PATCH_SIZES = {'byte': 1, 'word': 2, 'dword': 4}

# Patches Dolphin offers but leaves off that RecompArch turns on too: {file stem: [patch name]}.
# Kirby's Return to Dream Land (SUKE01/SUKJ01/SUKP01) carries MetaFortress, an anti-tamper
# layer of self-checking code. Recompiled, one of its checks fails even though the game's
# code in memory is byte for byte the disc's (checked Dec 8 2026: its first checksum, over
# 8026B9EC-8027F640, matches): it then jumps to an address it computes (80176978) and the
# game crashes in fn_806FAFC0 after the title screen. Dolphin's bypass turns its checks off
# (8017682C is the branch to that jump, for one).
ALSO_ON = {
    'SUKE01': ['Bypass Metafortress'],
    'SUKJ01': ['Bypass MetaFortress'],
    'SUKP01': ['Bypass Metafortress'],
}


def read_patches(path):
    """The patches the file turns on by default: [{"name", "writes": [[addr, size, value,
    compare or None], ...]}]. A write with a compare value only happens when memory holds it."""
    sec, name, defined, enabled = '', None, {}, []
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.strip()
            m = re.match(r'^\[(.+)\]$', line)
            if m:
                sec, name = m.group(1), None
                continue
            if sec == 'OnFrame_Enabled' and line.startswith('$'):
                enabled.append(line[1:].strip())
            elif sec == 'OnFrame':
                if line.startswith('$'):
                    name = line[1:].strip()
                    defined[name] = []
                elif name is not None and line.lower().startswith('0x'):
                    # address:size:value[:compare], maybe followed by a "# note"
                    p = [x.strip() for x in line.split('#', 1)[0].split(':')]
                    try:
                        if len(p) in (3, 4) and p[1] in PATCH_SIZES:
                            defined[name].append([int(p[0], 16), PATCH_SIZES[p[1]], int(p[2], 16),
                                                  int(p[3], 16) if len(p) == 4 else None])
                    except ValueError:
                        print(f'{os.path.basename(path)}: skipped patch line {line!r}', file=sys.stderr)
    stem = os.path.splitext(os.path.basename(path))[0]
    for want in ALSO_ON.get(stem, []):   # (the ones RecompArch turns on too: ALSO_ON)
        # (by the start of the name: Dolphin's names end with their authors, "[crediar]")
        names = [n for n in defined if n.lower().startswith(want.lower()) and defined[n]]
        if not names:
            print(f'{os.path.basename(path)}: no patch {want!r} to turn on (ALSO_ON)', file=sys.stderr)
        enabled += [n for n in names if n not in enabled]
    return [{'name': n, 'writes': defined[n]} for n in enabled if defined.get(n)]


def read_optional(path):
    """The codes the file offers that Dolphin leaves off (its Game Config's Patches and Gecko Codes
    tabs, unticked): [{"name", "kind": "patch", "writes": [...]}] for [OnFrame] patches not in
    [OnFrame_Enabled] (nor ALSO_ON), [{"name", "kind": "gecko", "lines": [[hi, lo], ...]}] for
    [Gecko] codes not in [Gecko_Enabled]. RecompArch offers them as game options (tools/stage.py
    dolphin_options): 16:9 widescreen for 149 games, 60 FPS for 35, and the like."""
    sec, cur = '', None
    patches, gecko, on_patch, on_gecko = {}, {}, set(), set()
    with open(path, encoding='utf-8', errors='replace') as f:
        for line in f:
            line = line.strip()
            m = re.match(r'^\[(.+)\]$', line)
            if m:
                sec, cur = m.group(1), None
                continue
            if not line or line.startswith(('#', ';', '*')):
                continue
            # (Dolphin enables a code by its name without the "[creator]" after it)
            short = lambda n: re.sub(r'\s*\[[^\]]*\]\s*$', '', n).strip()
            if sec == 'OnFrame_Enabled' and line.startswith('$'):
                on_patch.add(short(line[1:]))
            elif sec == 'Gecko_Enabled' and line.startswith('$'):
                on_gecko.add(short(line[1:]))
            elif sec == 'OnFrame':
                if line.startswith('$'):
                    cur = line[1:].strip()
                    patches[cur] = []
                elif cur is not None and line.lower().startswith('0x'):
                    p = [x.strip() for x in line.split('#', 1)[0].split(':')]
                    try:
                        if len(p) in (3, 4) and p[1] in PATCH_SIZES:
                            patches[cur].append([int(p[0], 16), PATCH_SIZES[p[1]], int(p[2], 16),
                                                 int(p[3], 16) if len(p) == 4 else None])
                    except ValueError:
                        pass
            elif sec == 'Gecko':
                if line.startswith('$'):
                    cur = line[1:].strip()
                    gecko[cur] = []
                elif cur is not None:
                    w = line.split()[:2]
                    if len(w) == 2 and all(len(x) == 8 for x in w):
                        try:
                            gecko[cur].append([int(w[0], 16), int(w[1], 16)])
                        except ValueError:
                            pass
    stem = os.path.splitext(os.path.basename(path))[0]
    also = [w.lower() for w in ALSO_ON.get(stem, [])]
    out = [{'name': n, 'kind': 'patch', 'writes': w} for n, w in patches.items()
           if w and short(n) not in on_patch and not any(n.lower().startswith(a) for a in also)]
    out += [{'name': n, 'kind': 'gecko', 'lines': l} for n, l in gecko.items() if l and short(n) not in on_gecko]
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('settings', help="Dolphin's Data/Sys/GameSettings folder")
    ap.add_argument('--commit', required=True, help='the Dolphin commit the folder is from (recorded in the file)')
    ap.add_argument('--out', default=os.path.join(os.path.dirname(__file__), '..', 'runtime', 'dolphin_game_flags.inc'))
    ap.add_argument('--values', default=os.path.join(os.path.dirname(__file__), '..', 'runtime', 'dolphin_game_values.inc'))
    ap.add_argument('--patches', default=os.path.join(os.path.dirname(__file__), 'data', 'dolphin_patches.json'))
    ap.add_argument('--options', default=os.path.join(os.path.dirname(__file__), 'data', 'dolphin_options.json'))
    a = ap.parse_args()

    rows, patches, values, options = [], {}, [], {}
    for name in sorted(os.listdir(a.settings)):
        stem, ext = os.path.splitext(name)
        # game IDs only: 1, 3 or 6 characters (not title IDs, revisions or other files)
        if ext.lower() != '.ini' or len(stem) not in (1, 3, 6) or not re.fullmatch(r'[A-Z0-9]+', stem):
            continue
        s = read_settings(os.path.join(a.settings, name))
        p = read_patches(os.path.join(a.settings, name))
        if p:
            patches[stem] = p
        o = read_optional(os.path.join(a.settings, name))
        if o:
            options[stem] = o
        set_bits, need_bits = [], []
        for bit, sec, key, need, _ in FLAGS:
            v = s.get((sec, key))
            if v is None:
                continue
            set_bits.append(bit)
            if v == need:
                need_bits.append(bit)
        if set_bits:
            rows.append((stem, set_bits, need_bits))
        for name_, sec, key, _ in VALUES:
            v = s.get((sec, key))
            if v is not None:
                try:
                    values.append((stem, name_, int(v, 0) & 0xFFFFFFFF))
                except ValueError:
                    print(f'{name}: skipped {key} = {v!r}', file=sys.stderr)
    if not rows:
        sys.exit('no settings found: is this Data/Sys/GameSettings?')

    with open(a.out, 'w', newline='\n') as f:
        f.write('// Generated by tools/dolphin_flags.py from the Dolphin emulator\'s Data/Sys/GameSettings\n')
        f.write(f'// (commit {a.commit}). Dolphin is GPL-2.0-or-later, used here under GPL-2.0-or-later.\n')
        f.write('// { game ID, its first 3 characters or its first letter, settings the file sets, needs }\n')
        for stem, set_bits, need_bits in rows:
            sb = ' | '.join(set_bits)
            nb = ' | '.join(need_bits) if need_bits else '0'
            f.write(f'{{ "{stem}", {sb}, {nb} }},\n')
    print(f'{len(rows)} entries -> {os.path.normpath(a.out)}')
    with open(a.values, 'w', newline='\n') as f:
        f.write('// Generated by tools/dolphin_flags.py from the Dolphin emulator\'s Data/Sys/GameSettings\n')
        f.write(f'// (commit {a.commit}). Dolphin is GPL-2.0-or-later, used here under GPL-2.0-or-later.\n')
        f.write('// { game ID, its first 3 characters or its first letter, which value, the value }\n')
        for stem, name_, v in values:
            f.write(f'{{ "{stem}", {name_}, 0x{v:08X}u }},\n')
    print(f'{len(values)} values -> {os.path.normpath(a.values)}')
    with open(a.patches, 'w', newline='\n') as f:
        json.dump({'source': f"Dolphin's Data/Sys/GameSettings, commit {a.commit} (GPL-2.0-or-later, used under GPL-2.0-or-later)",
                   'patches': patches}, f, indent=1)
        f.write('\n')
    print(f'{len(patches)} files with default patches -> {os.path.normpath(a.patches)}')
    with open(a.options, 'w', newline='\n') as f:
        json.dump({'source': f"Dolphin's Data/Sys/GameSettings, commit {a.commit} (GPL-2.0-or-later, used under GPL-2.0-or-later): "
                             'the codes it offers but leaves off, game options in RecompArch (tools/stage.py)',
                   'options': options}, f, indent=0)
        f.write('\n')
    print(f'{len(options)} files with optional codes -> {os.path.normpath(a.options)}')
    # what the files set that the tables leave out (FLAGS, VALUES, IGNORED), with how many
    # files set each value: settings that may matter to a game, to look at (and to map)
    used = {(sec, key) for _, sec, key, _, _ in FLAGS} | {(sec, key) for _, sec, key, _ in VALUES} | IGNORED
    unused = {}
    for name in sorted(os.listdir(a.settings)):
        if name.lower().endswith('.ini'):
            for (sec, key), v in read_settings(os.path.join(a.settings, name)).items():
                if (sec, key) not in used and not sec.startswith(('OnFrame', 'ActionReplay', 'Gecko', 'Patches')):
                    unused.setdefault(f'[{sec}] {key} = {v}', []).append(os.path.splitext(name)[0])
    report = os.path.join(os.path.dirname(a.patches), 'dolphin_unused.txt')
    with open(report, 'w', newline='\n') as f:
        f.write(f"# Dolphin game settings tools/dolphin_flags.py doesn't take (commit {a.commit}):\n"
                '# setting = value, how many files set it, the first of them. Map one in FLAGS/VALUES when\n'
                '# the runtime can act on it, or add it to IGNORED when it has nothing to do with RecompArch.\n')
        for k, files in sorted(unused.items(), key=lambda kv: -len(kv[1])):
            f.write(f'{k}    {len(files)}: {" ".join(files[:6])}{" ..." if len(files) > 6 else ""}\n')
    print(f'{len(unused)} settings not taken -> {os.path.normpath(report)}')


if __name__ == '__main__':
    main()
