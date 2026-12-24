#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 RecompArch contributors
"""Planted faults: changes one thing in a copy of xk_group6.c, builds it with the tests and looks whether they notice.

Usage: python3 xk_group6_faults.py [--only WORD] [--jobs N] [--cc clang|gcc] [--calls N] [--part K/N] [--numbers A,B,..]   (works in build/faults, at most 4 jobs)
Exit code 0 only if the unchanged file passes and every fault is found; 1 if a fault was missed; 2 if a run gave no answer
(a sanitizer that didn't start, twice): ERROR, run it again. Thread-checker runs go through `setarch <arch> -R` where it exists."""
import argparse, concurrent.futures, pathlib, platform, re, shutil, subprocess, sys

HERE = pathlib.Path(__file__).resolve().parent
# rule, what is wrong, old text, new text. The old text must stand exactly once in the file.
FAULTS = [
    ("R2/R50", "173 forgets the lowest 12 bits", "* PAGE + address % PAGE;\n    else say", "* PAGE;\n    else say"),
    ("R5", "unit stays marked after its last page", "        if (whole)\n            for (uint32_t k = 0; k < run; k++) unit_serves(behind + k, 0);\n        unit += run;", "        unit += run;"),
    ("R5", "a page of a serving unit counts as usable", "n.ram[page].owner == OWN_FREE && !(n.ram[page].flags & F_SERVES); }", "n.ram[page].owner == OWN_FREE; }"),
    ("R5", "place in the unit not kept", "commit_page(page, plan * n.unit + page % n.unit, bits, owner);", "commit_page(page, plan * n.unit + (page - larger(first, unit * n.unit)), bits, owner);"),
    ("R7", "hint isn't lowered when a page is free", "if (!serves && page < n.hint) n.hint = page;", "(void)serves;"),
    ("R8", "no zeros for window pieces", "        if (ram) memset(ram, 0, (size_t)count * PAGE);\n        xk_memory_lock();\n        if (st) st->calls = 0, st->notes = 0;\n    } else if (ram) {\n        memset(ram, 0, (size_t)count * PAGE);\n    }", "        xk_memory_lock();\n        if (st) st->calls = 0, st->notes = 0;\n    } else if (ram) {\n        (void)ram;\n    }"),
    ("R8", "no zeros for virtual pages", "            memset(all + (size_t)", "            if (0) memset(all + (size_t)"),
    ("R8", "no zeros for small blocks", "if (ram) memset(ram, 0, slots * SLOT);", "(void)ram;"),
    ("R9", "undo leaves parts shown", "        xk_pages_hide(unit * n.unit * PAGE, units * n.unit * PAGE);\n", ""),
    ("R9", "the kept page is given up for nothing", "if (n.spare == NONE || !units_enough(&st, wanted, spare_page())) return W_NO_RAM;", "if (n.spare == NONE) return W_NO_RAM;\n        if (!units_enough(&st, wanted, spare_page())) { spare_drop(); return W_NO_RAM; }"),
    ("R9", "199 writes its variables on failure", "leave(&talk);\n    if (call->ret != ST_OK) return;\n    write_variable(call->arg[0], base);\n    write_variable(call->arg[1], size);", "leave(&talk);\n    if (call->ret != ST_OK) { size = 0; }\n    write_variable(call->arg[0], base);\n    write_variable(call->arg[1], size);"),
    ("R10", "0x200 and 0x400 together allowed", "return (rights & 0x600u) != 0x600u;", "return 1;"),
    ("R10", "guard beside 0x01 allowed", "if (base == 0x01u) return rights == 0x01u;", "if (base == 0x01u) return !(rights & 0x600u);"),
    ("R12", "contiguous memory from the bottom up", "        page = find_high(st, count, align / PAGE, from, smaller(end, RAM_PAGES), NONE);", "        page = find_low(st, count, NONE);\n        if (page != NONE && (page < from || page % (align / PAGE) || page + count > end)) page = NONE;"),
    ("R12", "search goes on one page too low", "end = page - 1u; /* that", "end = page > 1u ? page - 2u : 0u; /* that"),
    ("R13", "the end of Highest is off by one", "(uint32_t)(((uint64_t)highest + 1u) / PAGE);", "(uint32_t)((uint64_t)highest / PAGE);"),
    ("R13", "Highest + 1 wraps around", "(uint32_t)(((uint64_t)highest + 1u) / PAGE);", "(highest + 1u) / PAGE;"),
    ("R13", "Lowest rounded down", "from = pages_of(lowest);", "from = lowest / PAGE;"),
    ("R14", "alignment ignored", "(end - count) / align * align;", "(end - count);"),
    ("R14", "odd alignment rounded down", "while (power < align) power *= 2u;", "while (power * 2u <= align) power *= 2u;"),
    ("R17", "171 accepts any page of a piece", "|| making(page) || n.ram[page].head != page)", "|| making(page))"),
    ("R18", "180 gives the whole size inside a piece", "((uint32_t)r->head + r->count - page) * PAGE;", "(uint32_t)r->count * PAGE;"),
    ("R20/R57", "one marked page doesn't keep the piece", "for (uint32_t page = head; page < (uint32_t)head + n.ram[head].count; page++)", "for (uint32_t page = head; page < head + 1u; page++)"),
    ("R20", "yes or no looks at all bits", "{ return (argument & 0xFFu) != 0; }", "{ return argument != 0; }"),
    ("R21/R27", "blocks touch each other", "sheet_with_room(st, slots + 1u); /* one", "sheet_with_room(st, slots); /* one"),
    ("R22/R51", "rounding up to pages wraps around", "return (uint32_t)((bytes + PAGE - 1u) / PAGE);", "return (uint32_t)(bytes + PAGE - 1u) / PAGE;"),
    ("R23", "4080 is the wrong side", "#define SMALL_MOST 4080u", "#define SMALL_MOST 4072u"),
    ("R25", "a block can be freed twice", "    *block->entry = 0;\n", ""),
    ("R25", "17 frees blocks of the program", "else if (block.program) say(&talk, W_PROGRAM, call->arg[0], 0);\n", ""),
    ("R27", "empty pages are never given back", "        sheet_drop(drop);\n    }\n}", "        n.spare = drop;\n    }\n}"),
    ("R27", "the higher empty page is kept but noted as the lower", "if (drop == n.spare) n.spare = i;", ""),
    ("R28", "gap of a page isn't filed again", "    s->blocks--;\n    sheet_file(i);", "    s->blocks--;\n    s->gap = 0; sheet_file(i); n.sheet[i].gap = 0;"),
    ("R29", "rights before the type", "    if (type != DO_RESET && (type & ~known", "    if (!rights_fine(rights)) return ST_RIGHTS;\n    if (type != DO_RESET && (type & ~known"),
    ("R29", "end of a range in 32 bits", "(uint64_t)*base + *size > (uint64_t)n.end * PAGE) return ST_ARGUMENT;", "*base + *size > n.end * PAGE) return ST_ARGUMENT;"),
    ("R29", "ZeroBits not checked", "if (zero_bits > 21u) return ST_ARGUMENT;", "if (zero_bits > 31u) return ST_ARGUMENT;"),
    ("R31", "end of the range computed after rounding", "count = pages_of((uint64_t)*base + *size) - first;", "count = pages_of(*size);"),
    ("R32", "first place not at 65536", "+ STEP_PAGES - 1u) / STEP_PAGES * STEP_PAGES);\n        return", "));\n        return"),
    ("R32", "highest place forgets the end of the entry before", "larger(n.first, n.range[i - 1u].first + n.range[i - 1u].count) : n.first;", "larger(n.first, n.range[i - 1u].first + n.range[i - 1u].count - 1u) : n.first;"),
    ("R33", "ZeroBits off by one bit", "(uint64_t)1 << (32u - zero_bits)", "(uint64_t)1 << (33u - zero_bits)"),
    ("R35", "commit across two reservations", "if (at == NONE || end > n.range[at].first + n.range[at].count) return ST_NO_FIT; /* R35 */", "if (at == NONE) return ST_NO_FIT;"),
    ("R36", "committed pages lose their contents", "            if (n.low[page] & V_HERE) continue;\n            commit_page", "            if (n.low[page] & V_HERE) { memset(xk_ram((n.low[page] & V_RAM) * PAGE, PAGE), 0, PAGE); continue; }\n            commit_page"),
    ("R36", "committed pages keep their old rights", "        for (uint32_t k = page; k < page + len; k++) n.low[k] = (n.low[k] & (V_RAM | V_NEW)) | bits;\n", ""),
    ("R37", "the reservation stays when there is no RAM", "            range_remove(at);\n            say(talk, failed", "            say(talk, failed"),
    ("R39", "reset looks at the first page only", "for (uint32_t page = first; page < end; page++)\n            if (!(n.low[page] & V_HERE)) return ST_NO_FIT;", "for (uint32_t page = first; page < first + 1u; page++)\n            if (!(n.low[page] & V_HERE)) return ST_NO_FIT;"),
    ("R42", "size 0 allowed inside a reservation", "if (first != n.range[at].first) return ST_NOT_START;", ""),
    ("R43", "right rest loses its rights", "range_insert(at, end, right, old.rights, 0);", "range_insert(at, end, right, 4u, 0);"),
    ("R43", "left rest is forgotten", "        if (left) {\n", "        if (left && !right) {\n"),
    ("R44", "a change of rights doesn't end the run", "while (next < end && (n.low[next] & ~V_RAM) == like) {", "while (next < end && (n.low[next] & V_HERE) == (like & V_HERE)) {"),
    ("R46", "pieces of the start can be freed", "if (n.range[at].placed) { /* R46 */", "if (0) {"),
    ("R47", "182 isn't told to the program", "            if (tell) {\n                xk_pages_rights((page - run) * PAGE, run * PAGE, what);", "            if (tell) {\n                (void)0;"),
    ("R48", "one lock too far", "(unlock ? 0u : 65535u)) return 0;", "(unlock ? 0u : 65534u)) return 0;"),
    ("R48", "175 forgets the last page", "(uint32_t)(((uint64_t)address + bytes - 1u) / PAGE) + 1u : first;", "(uint32_t)(((uint64_t)address + bytes - 1u) / PAGE) + (bytes < PAGE) : first;"),
    ("R49", "lock count stays after the page is given back", "    memset(&n.ram[page], 0, sizeof n.ram[page]);\n    n.ram[page].flags = serves;", "    { const uint16_t locks = n.ram[page].locks; memset(&n.ram[page], 0, sizeof n.ram[page]); n.ram[page].locks = locks; }\n    n.ram[page].flags = serves;"),
    ("R51", "the chip's piece grows over memory in use", "        if (page != spare_page()) return 0;\n        spare_in_the_way = 1;\n    }\n    if (spare_in_the_way && n.spare != NONE && spare_page() >= first && spare_page() < now) spare_drop();\n    if (first < now) {\n        if (!window_claim(&st, first,", "        if (page != spare_page()) continue;\n        spare_in_the_way = 1;\n    }\n    if (spare_in_the_way && n.spare != NONE && spare_page() >= first && spare_page() < now) spare_drop();\n    if (first < now) {\n        if (!window_claim(NULL, first,"),
    ("R52", "reserved memory counts placed pieces", "    if (!placed) n.reserved += count;", "    n.reserved += count;"),
    ("R56", "two pieces may overlap in RAM", "if (behind == NONE ? !unit_usable(there, NONE) : behind != there) return W_NO_RAM;", "(void)there;"),
    ("R57", "locks outlive a restart", "            n.ram[page].locks = 0;\n        }\n    }\n    n.chip", "        }\n    }\n    n.chip"),
    ("R59", "five lines", "#define LINES_EACH 4u", "#define LINES_EACH 5u"),
    ("Order", "hidden before the rights are 0", "            xk_pages_rights(page * PAGE, len * PAGE, 0);\n            page += len;", "            page += len;"),
    ("Order", "shown page by page", "while (unit + run <= unit_last && (run + 1u) * n.unit <= RUN_MOST", "while (0 && unit + run <= unit_last"),
    ("Threads", "175 works outside the lock", "    if (!enter(&talk, F_175)) return;\n    for_pages(&talk, W_LOCK, call->arg[0], call->arg[1], visit_lock, (uint32_t)yes(call->arg[2]), 0);\n    leave(&talk);", "    if (!enter(&talk, F_175)) return;\n    leave(&talk);\n    talk.lines = 0;\n    for_pages(&talk, W_LOCK, call->arg[0], call->arg[1], visit_lock, (uint32_t)yes(call->arg[2]), 0);"),
    # round 2 (R60 to R65), third writer
    ("R60", "stretches of 64 calls", "if (st->may && (st->calls + calls > CALLS_IN_STRETCH", "if (st->may && (st->calls + calls > 4u * CALLS_IN_STRETCH"),
    ("R60", "commit shows everything in one stretch", "        stretch_need(&st, 2, (to - from) * 3u);\n        for (uint32_t page = from; page < to; page++) commit_page", "        for (uint32_t page = from; page < to; page++) commit_page"),
    ("R61", "182: rights over RAM that isn't neighbouring", "cut = page == LOW_PAGES || (page < LOW_PAGES && run && (n.low[page] & V_RAM) != (n.low[page - 1u] & V_RAM) + 1u);", "cut = page == LOW_PAGES;"),
    ("R61", "199: units joined that aren't RAM neighbours", "unit_behind(unit + run, 0) == behind + run &&", "unit_behind(unit + run, 0) != NONE &&"),
    ("R62", "chosen RAM still counts as available", "number[1] = n.owned[OWN_FREE] - n.pending;", "number[1] = n.owned[OWN_FREE];"),
    ("R62", "new pages answer before the call is done", "return (v & V_HERE) && !((v & V_NEW) && n.hiding);", "return (v & V_HERE) != 0;"),
    ("R62", "a failed commit keeps its chosen pages counted", "            n.pending -= to - from;             /* only chosen */\n", ""),
    ("R62", "176 locks a page of the commit at work", "|| (r->flags & F_NEWC && n.hiding) ", ""),
    # round 3 (R60, R63, R14, ROUND-2.md part 2): the verifier's five planted faults of round 2 and new ones
    ("R60", "zeros of a window piece inside the lock", "    if (count * PAGE > ZEROS_IN_LOCK) {\n        if (st) stretch_keep(st);", "    if (0) {\n        if (st) stretch_keep(st);"),
    ("R60", "zeros of a commit inside the lock", "const int outside = st.may && (uint64_t)new_pages * PAGE > ZEROS_IN_LOCK;", "const int outside = 0;"),
    ("R60", "the notes limit of a stretch is ignored", " || st->notes + notes > NOTES_IN_STRETCH)) stretch_gap(st);", ")) stretch_gap(st);"),
    ("R60", "the choose step of a commit in one stretch", "                        stretch_need(&st, 0, n.unit * 2u);\n                        if (unit_usable(next, NONE)) break;", "                        if (unit_usable(next, NONE)) break;"),
    ("R60", "a window piece claimed in one stretch", "        const uint32_t piece = st ? smaller(count - done, CLAIM_MOST) : count - done;\n        if (st) stretch_need(st, 0, piece * 2u);", "        const uint32_t piece = count - done;"),
    ("R63", "15 takes the second lock for its whole call", "    if (!enter(&talk, F_15)) return;\n    call->ret = pool_take(&st, &talk, call->arg[0], call->arg[1], 0);\n    stretch_kept_back(&st);\n    leave(&talk);", "    xk_memory_work_begin();\n    if (!enter(&talk, F_15)) { xk_memory_work_end(); return; }\n    call->ret = pool_take(&st, &talk, call->arg[0], call->arg[1], 0);\n    stretch_kept_back(&st);\n    leave(&talk);\n    xk_memory_work_end();"),
    ("R14", "an alignment of exactly 64 MB is refused", "if (align > RAM_BYTES) return 0;", "if (align >= RAM_BYTES) return 0;"),
    ("Threads", "173 works without the lock", "    if (!enter(&talk, F_173)) return;\n    if (address >= DEVICES) call->ret = address;\n    else if (window_page(address) != NONE) call->ret = address - WINDOW;\n    else if (address < WINDOW && low_here(address / PAGE))\n        call->ret = (n.low[address / PAGE] & V_RAM) * PAGE + address % PAGE;\n    else say(&talk, W_NO_PHYSICAL, address, 0);\n    leave(&talk);", "    if (!enter(&talk, F_173)) return;\n    xk_memory_unlock();\n    if (address >= DEVICES) call->ret = address;\n    else if (window_page(address) != NONE) call->ret = address - WINDOW;\n    else if (address < WINDOW && low_here(address / PAGE))\n        call->ret = (n.low[address / PAGE] & V_RAM) * PAGE + address % PAGE;\n    xk_memory_lock();\n    leave(&talk);"),
    ("R49", "what 199 collected is lost when the lock is given back", "        *kept += n.freed_locked;\n", ""),
    # round 4: the verifier's planted faults of round 3 (V1, V3, V4; 73 above stays) and the "taken meanwhile" paths
    ("R60", "zeros of a commit up to 1 MB inside the lock (V1)", "const int outside = st.may && (uint64_t)new_pages * PAGE > ZEROS_IN_LOCK;", "const int outside = st.may && (uint64_t)new_pages * PAGE > 0x100000u;"),
    ("R60", "zeros of a window piece up to 1 MB inside the lock", "    if (count * PAGE > ZEROS_IN_LOCK) {\n        if (st) stretch_keep(st);", "    if (count * PAGE > 0x100000u) {\n        if (st) stretch_keep(st);"),
    ("R60", "the range walk of 175/178/182 counts no notes (V4)", "        stretch_need(&st, 0, 2);\n        fine = visit(page, what);", "        fine = visit(page, what);"),
    ("R62", "the window claim doesn't look at its pages again after a gap (V3)", "            if (st && !usable(page)) { /* taken meanwhile", "            if (0) { /* taken meanwhile"),
    ("R9", "1c keeps its chosen units marked", "                            unit_serves(was & ~PLAN_NEW, 0);\n", ""),
    ("R62", "1c forgets the chosen pages in n.pending", "                        n.pending -= new_pages - new_unit_pages + chosen_new;\n", ""),
]
# This one is for the thread checker: the ordinary tests can miss it.
THREAD_FAULTS = {"175 works outside the lock", "173 works without the lock"}


def one(job):
    number, (rule, what, old, new), source, cc, calls = job
    folder = HERE / "build" / "faults" / str(number)
    folder.mkdir(parents=True, exist_ok=True)
    if source.count(old) != 1:
        return number, rule, what, "BAD FAULT: text stands %d times" % source.count(old)
    (folder / "xk_group6.c").write_text(source.replace(old, new), newline="\n")
    sanitize = ["-fsanitize=thread"] if what in THREAD_FAULTS else []
    build = subprocess.run([cc, "-std=c11", "-O1", "-w", "-DXK_GROUP6_CHECK", "-I", str(HERE), "-I", str(HERE.parent), *sanitize,
                            str(folder / "xk_group6.c"), str(HERE / "xk_group6_test.c"), "-o", str(folder / "t"), "-lpthread"], capture_output=True, text=True)
    if build.returncode:
        return number, rule, what, "BAD FAULT: doesn't build: " + build.stderr[:300]
    words = ["threads", "1500"] if sanitize else ["all", calls]
    # Round 4: the thread checker of gcc can't start on this kernel with address randomization on: run it under setarch -R.
    prefix = ["setarch", platform.machine(), "-R"] if sanitize and shutil.which("setarch") else []
    for attempt in (1, 2):
        try:
            run = subprocess.run([*prefix, str(folder / "t"), *words], capture_output=True, text=True, timeout=300, errors="replace")
        except subprocess.TimeoutExpired:
            (folder / "t").unlink()
            return number, rule, what, "found (doesn't end)"
        text = run.stdout + run.stderr
        # Round 4: a sanitizer that didn't start (or a run that printed nothing and didn't die by a signal) is no answer at all:
        # neither found nor passed. Run it once more; if it fails again, it is an ERROR that somebody must run again.
        if not did_not_start(run.returncode, text):
            break
    (folder / "t").unlink()
    if did_not_start(run.returncode, text):
        return number, rule, what, "ERROR (run again): the test didn't start: exit %d, %s" % (run.returncode, text.strip()[:100] or "no output")
    if run.returncode == 0:
        return number, rule, what, "passes" if old == new else "NOT FOUND"
    if run.returncode < 0:
        return number, rule, what, "found (crash, signal %d)" % -run.returncode
    first = re.search(r"^(FAILED .*|.*WARNING: ThreadSanitizer.*)$", text, re.M)
    return number, rule, what, "found: " + (first.group(1)[:110] if first else "stopped with %d" % run.returncode)


START_FAILURES = ("FATAL: ThreadSanitizer", "unexpected memory mapping", "Shadow memory range", "ThreadSanitizer: failed", "AddressSanitizer: failed")
# Lines that only a test program that really ran writes (its own results, or a sanitizer's report about the code).
RAN = ("FAILED", "PASSED", "WARNING: ThreadSanitizer", "ERROR: AddressSanitizer", "runtime error:", "round ", "threads, unit", "rules and tables")


def did_not_start(code, text):
    """True if a run gave no answer: a sanitizer's start failure in the output; exit 66 (the thread checker's exit code, also
    when it couldn't start) with nothing in the output that only a test that ran writes; or an exit code other than 0 and 1
    without any output and without a signal. Exit 66 together with a race report or a FAILED line is a real finding."""
    if any(words in text for words in START_FAILURES):
        return True
    if code == 66 and not any(words in text for words in RAN):
        return True
    return code not in (0, 1) and code > 0 and not text.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--only", default="", help="only faults with this word in their description")
    parser.add_argument("--jobs", type=int, default=2, choices=(1, 2, 3, 4))
    parser.add_argument("--part", default="1/1", help="K/N: only every N-th fault, starting with the K-th (to split a long run)")
    parser.add_argument("--numbers", default="", help="only these faults, by their number in the whole list, e.g. 3,17,80")
    parser.add_argument("--cc", default="clang", help="compiler (gcc where clang's thread checker is missing)")
    parser.add_argument("--calls", default="3000", help="random calls of the whole test for each fault")
    options = parser.parse_args()
    source = (HERE / "xk_group6.c").read_text().replace("\r\n", "\n")
    part, parts = (int(x) for x in options.part.split("/"))
    # numbers stay those of the whole list, so a part's lines can be put together with the others
    numbers = {int(x) for x in options.numbers.split(",")} if options.numbers else None
    chosen = [(i + 1, f) for i, f in enumerate(FAULTS) if options.only in f[1] and i % parts == part - 1 and (numbers is None or i + 1 in numbers)]
    jobs = [(0, ("-", "the unchanged file", "#include <string.h>", "#include <string.h>"), source, options.cc, options.calls)]
    jobs += [(i, fault, source, options.cc, options.calls) for i, fault in chosen]
    missed = errors = 0
    with concurrent.futures.ThreadPoolExecutor(options.jobs) as pool:
        for number, rule, what, result in pool.map(one, jobs):
            fine = result == "passes" if number == 0 else result.startswith("found")
            missed += not fine and not result.startswith("ERROR")
            errors += result.startswith("ERROR")
            print("%s %2d %-8s %s -> %s" % ("ok " if fine else "ERR" if result.startswith("ERROR") else "BAD", number, rule, what, result), flush=True)
    shutil.rmtree(HERE / "build" / "faults", ignore_errors=True)
    print("%d planted faults, %d not found, %d errors (run again)" % (len(chosen), missed, errors))
    return 1 if missed else 2 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
