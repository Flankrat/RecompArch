# Licence history

RecompArch is licensed under GPL-3.0-or-later. Until 18 December 2026 it was GPL-2.0-only,
because it began as a fork of yunophilia's
[BlackKnightRecomp](https://github.com/yunophilia/BlackKnightRecomp), which is
GPL-2.0-only; it then moved to GPL-2.0-or-later, and later that day to GPL-3.0-or-later
(see [The second move](#the-second-move-gpl-30-or-later)). This page records how the
project moved: what was replaced, how the new code was written, what text still matches
BlackKnightRecomp and why, where the method has limits, and where the records are. It
states what the project's own records show; it is not a legal opinion.

| Licence | Until | Last commit |
|---|---|---|
| GPL-2.0-only | 18 December 2026 | `b15415e70def85a7690ccfb3120bc9bee51395bc` |
| GPL-2.0-or-later | 18 December 2026 (the same day) | `a3b07d8c2cdc81e1ceabe6cf4939b2944eef6fbe` |
| GPL-3.0-or-later | now | |

Thank you, yunophilia, for the project RecompArch grew from.

## Short version

- **Before:** RecompArch's history holds 90 commits from BlackKnightRecomp (10 October to
  16 November 2026, upstream head `497c652`). Every other commit up to the start of this
  work (`a26f34c`, 15 December 2026) was made by or for the project owner, who relicensed
  that work to GPL-2.0-or-later.
- **What was done (15-18 December 2026):** every piece of code that came from
  BlackKnightRecomp was replaced, either by a port of a GPL-2.0-or-later, MIT or
  public-domain source that does the same job (mostly Dolphin), or by a rewrite made by
  people who had not seen the old code, from a description of what it must do.
- **What still matches:** text that an interface, an API, a file format, the hardware or a
  fact about the games dictates, and common idioms. Each such stretch is either declared by
  content or covered by an allow entry with a reason (see
  [What still matches](#what-still-matches-blackknightrecomp-and-why)).
- **Limits:** a rewrite made from a description can keep the old order of steps where the
  description lists them in order, and the checks are made of tools with known blind spots
  (see [Limits](#limits-of-the-method)).

## The units and the tiers

A provenance audit on 15 December 2026 (git blame of every file against BlackKnightRecomp's
commits) found about 31,500 lines still attributed to upstream, about 15,300 of them
substantive code, in about 200 code files. The work was split into units (A: tools, data,
docs; B: platform layer, services, mods, user interface; C: recompiler, CPU, graphics, IOS,
hardware, kernel, audio), each given one of four tiers by how much creative shape the old
code had:

| Tier | Used for | How it was replaced |
|---|---|---|
| T0 | data, docs, fixtures, headers | removed, regenerated with clean tools, or rewritten by the owner |
| T1 | parts that another compatible project already does: the CPU interpreter, most of IOS and the hardware registers, the FIFO decoder, the vertex loader, the texture decoder, HD textures, WPAD | ported from the named source (Dolphin at commit 44f6a70, Aurora, powerpc-rs' `isa.yaml`, rcheevos' MD5, Steve Reid's public-domain SHA-1), keeping that source's header; nobody wrote a description from the old code |
| T2 | thin code whose content an API, a file format or the hardware mostly dictates: platform glue, HLE, UI blocks, tools | two roles: one session read the old unit and wrote an interface-and-behaviour note (no code, no pseudocode, no old comments); a second session that never saw the old unit wrote the code from the note and public references |
| T3 | code with real design of its own: the recompiler's function generator, the function-boundary analysis, the shader generators, the mod system, the TAS runtime (nine units) | full clean room: spec writer, a fresh spec reviewer, a test author whose tests had to pass on the old build first, an implementer, a verifier, each a separate session |

Every unit kept its interfaces and its behaviour ("like for like"): a rewritten unit must
behave as the old one did, and a ported unit as its source does. Deliberate differences were
ruled one by one and recorded.

After the units, a whole-tree pass (17-18 December) looked at every tracked file of the
integrated tree: upstream-blamed lines no unit had covered went to nine more clean-room
batches (R1-R9, same method as T2), the rest to paperwork (declarations and allow entries,
each ruled), and a final wording round. Follow-up batches came after the final review:
N1 gave 29 functions descriptive parameter names in place of numbered ones; O1 rewrote
five functions whose statement order had stayed the old one (see
[Limits](#limits-of-the-method)); R10 rewrote three passages that the removal of the
clean-room brace markers had exposed; N2 (N2a-N2c) renamed internal names still spelled as
in BlackKnightRecomp (see [How the clean side was kept clean](#how-the-clean-side-was-kept-clean));
and R11 rewrote the Linux game window's state block and size helper and renamed one more
local.

## How the clean side was kept clean

The people who read the old code ("dirty" roles: leads, note and spec writers, reviewers)
wrote no product code. The people who wrote the new code ("clean" roles: implementers and
test authors) never had the old code. All roles were AI agent sessions (Claude models)
directed by the owner; each role was a separate session.

- **Closed folders.** An implementer got only its own folder: an export of the current
  tree with the unit's old code cut out (marked gaps, or the whole unit stubbed), the note
  or spec, and the public references the request named (for example Dolphin's source, the
  IBM PowerPC manuals, an API's documentation). Not given: the old unit, BlackKnightRecomp,
  the relicense work folders, other units' folders, git history beyond its own tree.
- **Spec check.** A note or spec went to the clean side only after a leak check
  (`spec_leak.py`): no 12-token run shared with BlackKnightRecomp, few code-shaped lines, no
  internal names of the old unit. Notes listed declarations by meaning or alphabetically,
  without the old parameter names, and stated any required order as a fact.
- **Access logs.** Each clean session kept a log of every file it read and command it ran;
  the coordinator scanned it for forbidden paths. These sessions ran without a hook that
  would have blocked forbidden reads, and the logs are self-kept: weaker evidence than a
  transcript the session could not edit. The records say so wherever they rely on them.
- **Output checks decide.** Whatever the process, the code itself had to pass the checks
  below. A recall sign (a name private to the old code, or a shared run not explained by
  the note) discarded the output, and a fresh implementer started again; tainted output was
  never patched up. Runs that were fully explained by names the note dictated went to a
  fix round that reshaped them.
- **Names.** Names that a unit's behaviour note required (public interfaces, declared data
  and the names retained code already used) were kept as the note gave them and were not
  re-derived. After the rewrite batches, a whole-tree scan for internal names (file-local
  functions, variables, types, constants and locals) still spelled as in BlackKnightRecomp
  was run, and every one it could not explain was renamed (batches N2a-N2c, the last one in
  R11), each rename proven to change nothing else. The names it left are: names a note or an
  interface dictates, the declared game-address labels, generated arrays named after the
  public disc IDs, and common one-word names in files that never had a BlackKnightRecomp
  counterpart.

## The checks

- **Similarity gate** (`cr_gate.py`, run on every merge): no run of 30 or more tokens shared
  with BlackKnightRecomp in three views of the text (raw; code without comments; normalised,
  with names and constants erased), and the number of upstream-blamed lines never rises. A
  shared run is allowed only by an allow entry that names the run's fingerprint, file and
  lines and gives a kind (`retained-interface`, `idiom`, `algorithm`, `run` for data and
  facts, `file`) and a reason, each judged by the coordinator.
- **Finished-unit check:** a finished unit's files have no blocking run, and every line git
  blame still gives to upstream is declared by content with a reason.
- **Wording scans:** comments and strings sharing 5 or 6 consecutive words with
  BlackKnightRecomp's comments and strings, in C/C++ and in every other text file.
- **Structure and order:** a structure similarity measure per function, a check that no
  parameter name moved position between declaration and definition, and an order scan
  (`order_scan.py`) that compares the sequence of calls, checks and assignments of each
  rewritten function with the same-named function upstream.
- **Behaviour:** per unit, old against new: differential harnesses (for example 150,000 CPU
  cases with 0 differences for R1, 14,311 renderer cases for R2, 189,304 floating-point
  cases per form for the recompiler's three code variants), mutation tests to show the
  harnesses would notice a change, unit test programs on Windows and Linux, recorded
  graphics command streams replayed with every picture compared byte for byte on three
  back ends, and muted game runs on the PC.
- **Reviews:** every unit had two independent reviews (a read-only review and a hands-on
  review that builds, tests and plants faults). T3 units and other risky ones also had a
  Fable review, given only after the first review passed. The mod system had a group Fable
  review, and the final tree a Fable review of the C group (CPU, graphics, IOS, hardware,
  kernel, audio) that compared the whole product with the build from before the relicense.

## Timeline

| Date (2026) | What |
|---|---|
| 10 Oct - 16 Nov | BlackKnightRecomp's commits (upstream head `497c652`) |
| 15 Dec | provenance audit, plan, check tools; last commit before the work: `a26f34c` |
| 15-16 Dec | T0, T1 and T2 units merged one at a time, each gated and built |
| 16-18 Dec | the nine T3 units (in-session agents); the last, the recompiler's function generator, merged on 18 Dec |
| 17-18 Dec | whole-tree pass: dry run, paperwork, rewrite batches R1-R9, final wording round |
| 18 Dec | shipped recorded shader pipeline lists removed (owner ruling); C-group Fable review; N1 and O1 follow-ups; licence flip; follow-up batches R10, N2 (N2a-N2c) and R11 |
| 18 Dec | licence audit for GPL-3.0-or-later (every component linked, bundled or fetched) |
| 18 Dec | second move: GPL-2.0-or-later to GPL-3.0-or-later (the last commit before it: `a3b07d8c2cdc81e1ceabe6cf4939b2944eef6fbe`) |

## What still matches BlackKnightRecomp, and why

At integration commit `2e580f3`, before the late follow-up batches (R10, N2 and R11, which
only lowered the count) and the flip, git blame still attributed about
6,060 substantive lines to BlackKnightRecomp's commits. None is in a blocking run, and each
one is either declared by content or inside an allowed run. They fall into these kinds:

- **Retained interfaces.** Names and signatures other code, generated game code or players'
  files depend on: function names and signatures that other RecompArch files call, the
  layout and names of `PPCContext` and the `PPC_*` macros (fixed by `static_assert`s and used
  by every recipe and all generated game code), `config.ini` sections and keys, command-line
  flags, TAS script keywords, install-record and mod-record JSON field names, folder
  layouts, shader-cache and HD-texture names. Changing them would break callers or players'
  files without making the code more the project's own. The helper bodies behind them were
  rewritten.
- **API and ABI facts.** Calls and structure fills an operating-system or library API
  requires in a given form (Win32, Direct3D 11, DXGI, WinHTTP, libcurl, SDL, vkd3d, JNI).
  One case is recorded separately: the x86-64 fiber switch in
  `runtime/platform/linux/fiber.cpp` keeps 28 lines equal to the old ones; a clean
  implementer given only an ABI note wrote the same register saves, control-word saves and
  stack swap, which the System V psABI fixes (19 lines) or common convention names (9 lines).
- **Hardware and format facts.** Register maps and addresses, bit layouts, file-format
  constants and tables, and the order a format stores things in.
- **Facts about the games and discs.** Data rows such as release tables (game IDs, regions,
  console settings), file lists, symbol and address lists, read from the discs and stated
  the same way because they are the same facts.
- **Common idioms.** Short stock forms anyone writes the same way (UTF-8 path helpers,
  `sys.path.insert` imports, a write-to-temp-and-rename, case folding), each allowed with
  its reason.
- **Dolphin text.** Lines BlackKnightRecomp itself had taken from Dolphin
  (GPL-2.0-or-later) come back in RecompArch's Dolphin ports, so blame still points at the
  upstream commit (`runtime/ios/device.h`, `runtime/ios/fs_files.cpp`); they are Dolphin's.
- **Owner data that happens to match.** The shipped shader key lists
  (`data/shadercache/vs_keys.bin`, `ps_keys.bin`) are records of the games' graphics state
  that the owner's own play recorded; 18 of their 4,749 records equal a record of
  BlackKnightRecomp's lists, because the same game state gives the same key. The recorded
  pipeline lists were removed from the repository on 18 December.
- **Third-party test data.** `tools/mods_test/data/rar4.rar` and `rar5.rar` are two of
  the archives libarchive tests itself with (libarchive v3.8.9, BSD-2-Clause; SHA-256
  `d421b86f6290aefad61b2a36737253b2b30fe27c156bd95abfc230f24fe0307e` and
  `68f9d7e2662cd5bc5607ba9c6bf1edbf121cf3b08011a7d8643091791750a7c8`).
- **Text that cannot carry a declaration.** 17 Markdown code-fence lines (```` ``` ````) in
  `README.md`, `docs/linux.md` and `docs/tas.md`.

The records behind these numbers: the gate's allow list (1,523 entries at the release head
`15e2829`, after the last rewrite batch: 919 idiom, 267 run, 245 retained-interface,
91 algorithm, 1 file), and the per-unit declaration lists (4,051 declared lines in the
whole-tree lists at `213d9ed`, plus the declaration lists of the T3 units). The whole-tree
check of the release head `15e2829` (18 December 2026, after batch R11) found 0 blocking
runs, and 0 substantive upstream-blamed lines that are neither declared nor inside an
allowed run.

Some allowed runs hold a few statements rather than one: a handful of stretches of 2 to 5
statements, each inside an allow entry and each fixed by the hardware or by retained names
(the interrupt update in `runtime/gx/gx_fifo.cpp`, the half-line formulas in
`runtime/hw/vi.cpp`, the tail of a copy loop in `runtime/install/install.cpp`, `read32` in
`tools/rso.py`, accessors in `tools/recomp.py`). One allowed statement in
`runtime/gx/renderer.cpp` (the texture-register bank choice) keeps upstream's expression with
renamed parameters; it is one statement fixed by the two register banks.

Log and error messages were rewritten in the project's own words, so most of them differ from
the build before the relicense. A 5-word scan still finds about 730 short phrases shared with
BlackKnightRecomp's comments and strings at `213d9ed`: fixed terms and API names, and
five-word overlaps in newly written text that the record judged common phrasing (upstream-
blamed lines and 6-word overlaps were reworded).

## Limits of the method

- **Order from a note.** T2 and R-batch rewrites were written from behaviour notes that list
  steps in order. Where an API or the data flow makes an order natural (options before the
  call that uses them, read a header before what it describes, open, read, close), the
  rewritten function can keep the old order of calls, and in several it does. The
  C-group review found one function (`Http_Fetch`) whose free choices of order had also
  stayed the old ones; an order scan of the whole tree then found five such functions, which
  batch O1 rewrote from an outcome-only note (every set by topic or alphabetically, fixed
  orders only as API facts). The others the scan ranked high were judged to keep only orders
  that the API, the hardware layout or the data flow makes natural. The notes of the late
  batches (O1, R10, R11) gave outcomes only.
- **The order scan paired functions by name only.** It compared each rewritten function with
  the upstream function of the same name (197 pairs). A rewrite that renamed, split or
  merged a function was not compared, so "no other case" means "none among the named
  pairs". It also ignores plain local arithmetic, compares Python only at the level of calls,
  checks and attribute stores, and skips functions that are less than half rewritten.
- **Blind spots of the similarity gate.** A run shorter than 30 tokens is not reported. The
  normalised view erases names and constants and skips comments, so it catches renamed
  copies but also flags any same-shaped code (which is why its hits are judged, not
  blocked automatically), and it cannot see order or structure beyond a run. Git blame
  follows moved and copied lines only as far as its `-M -C` detection reaches.
- **Allow reasons.** Many allow entries share one stock sentence ("written by the clean-room
  implementer from the note; the match is API calls plus what the note specifies"). The
  process behind them may be sound, but such a reason gives a later reader little to check.
- **Self-kept access logs** (above) and **in-session agents** without a blocking hook.
- **Training data.** The plan's check found that the implementer model's training data ends
  in June 2026, before BlackKnightRecomp's first commit; another public project
  (CastawayRecomp) shares about 14,700 lines with BlackKnightRecomp and its first publication
  date was not verified. The record relies on context control and on the output checks, not
  on this date.
- **Behaviour evidence has gaps.** Some review findings about tests that miss planted faults
  are open as follow-ups; the old-against-new picture proofs used Wii recordings, and a
  GameCube recording is to be added.

## The second move: GPL-3.0-or-later

On 18 December 2026, the same day as the first move, RecompArch moved from GPL-2.0-or-later to
GPL-3.0-or-later. The last commit under GPL-2.0-or-later is
`a3b07d8c2cdc81e1ceabe6cf4939b2944eef6fbe` (18 December 2026); everything up to it
stays available under GPL-2.0-or-later.

**Why.** RecompArch is meant to become one program for several console families, not a
GameCube/Wii program with other consoles' games as separate programs beside it. The code such
a program needs is not all compatible with version 2 of the GPL: Apache-2.0 code above all
(the Xbox 360 core's glslang and Vulkan-Headers inside ReXGlue, and later cores' libraries),
which the GPL version 3 accepts and version 2 does not. Under GPL-2.0-or-later the project
kept Apache-2.0 code out of the main program and ran the Xbox cores as separate programs so
that the version-2 option stayed real; under GPL-3.0-or-later that rule is no longer needed,
and the cores can move into the main program.

**What was checked first.** A licence audit on 18 December 2026 (an engineering reading of
licence texts and build files, not legal advice) went through every component linked into,
bundled with or fetched for each shipped program: the Windows and Linux programs, the Android
app and its core, the build kit and toolchain, both Xbox cores and their SDKs, and the game
patches in the recipes. It found:

- **Nothing that is GPL-2.0-only or otherwise incompatible with GPL-3.0.** Every Dolphin file
  RecompArch ports is GPL-2.0-or-later upstream (checked file by file against Dolphin's
  source at the ported commit); the other libraries are MIT, BSD, zlib, 0BSD, public domain,
  MPL-2.0 (mGBA, without the "Incompatible With Secondary Licenses" notice), LGPL-2.1 (libusb,
  vkd3d-shader, ReXGlue's FFmpeg and libmspack, xboxrecomp's parts from xemu),
  GPL-2.0-or-later (xdelta3) or Apache-2.0. No Steamworks or other proprietary SDK is linked;
  the operating systems' own libraries fall under the GPL's system library exception.
- **Apache-2.0 code was already in the Android releases.** The Android app compiles AndroidX,
  Material Components and the Kotlin standard library (Apache-2.0) into the same APK as
  RecompArch's GPL code, and sentry-native always builds libunwindstack (Apache-2.0, from the
  Android Open Source Project) into the Android program `librecomparch.so`. Under
  GPL-2.0-or-later that was a conflict in the Android releases published before this move
  (v0.1.51 among them), because Apache-2.0 is not compatible with version 2 of the GPL. Under
  GPL-3.0-or-later it is allowed, so this move resolves it; the missing licence notices
  (libunwindstack, sentry's mpack, nod's Rust crates) were added to the shipped `licenses/`
  folder with the move.
- **Nobody else needed asking.** The GPL-2.0-or-later code is the owner's (his commits and the
  commits made for him), Dolphin's (whose "or later" allows GPL-3.0), and other projects'
  compatible code under its own licence; BlackKnightRecomp's code had already been replaced.
  RecompArch has had no outside contributors, and contributions were already asked for under
  GPL-2.0-or-later, which can be distributed under GPL-3.0-or-later.

**What changed.** The LICENSE file is now the GPL version 3 text. The owner's files' SPDX
lines say `GPL-3.0-or-later`. Files ported from Dolphin keep Dolphin's copyright notice and
its `GPL-2.0-or-later` line, as Dolphin wrote them; they are used inside the GPL-3.0-or-later
program under Dolphin's "or later". MIT, Apache-2.0 and GPL-3.0 files (the Xbox core folders,
the Gradle wrapper, Melee's Slippi options) keep their own licences. Slippi's Gecko codes are
GPL-3.0 with no "or later", so a Melee build that includes them is GPL-3.0-only.

**What this move rests on.** The move to GPL-2.0-or-later already depended on the clean-room
rewrite of BlackKnightRecomp's code (GPL-2.0-only) described above, and this move depends on
it in the same way, with higher stakes. Under GPL-2.0-or-later, a leftover that was judged
to be BlackKnightRecomp's protected expression would at worst have left the program usable
only under version 2. Under GPL-3.0-or-later the same leftover would be GPL-2.0-only code in a
GPL-3.0 program, which the GPL does not allow. The [Limits](#limits-of-the-method) above
apply here with that weight. Nothing the rewrite kept rests on version 2 itself: everything in
[What still matches](#what-still-matches-blackknightrecomp-and-why) is kept because it is an
interface, an API, a hardware or format fact, a fact about the games, a common idiom or
someone else's compatible code, and those reasons hold the same under version 3.

**What is given up.** Code written after the move is no longer GPL-2 compatible: it can't go
into Dolphin or a GPL-2.0-only project unless its author licenses it to them separately.

## Where the records are

The working records are kept by the maintainer outside this repository, in the relicense
work folder, and can be published or shown on request:

- the plan (tiers, rules, the mixed-function and retained-interface rules) and the audit;
- per unit: the interface-and-behaviour note or spec, its leak check, the access logs, the
  reviews (read-only, hands-on, Fable), the gate logs and the merge record (one row per merge,
  with commits, reviews, gate, builds and tests);
- the gate's allow list (`allow.json`, every entry with kind and reason) and the declaration
  lists by content (`declare-*.md`), with the paperwork checks that compared them with the
  tree;
- the whole-tree dry runs and final counts, the order scan and its rulings, the C-group Fable
  review;
- the list of deliberate behaviour differences (intended changes) and the follow-up list;
- the GPL-3.0-or-later licence audit (18 December 2026) and the record of the second move
  (which files were relabelled and which kept their licence line, with the check that only
  licence lines changed).

The check tools (similarity gate, scans, harnesses) are kept in the maintainer's toolbox and
are not part of this repository either.
