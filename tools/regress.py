#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Local regression runner: plays TAS scripts and FIFO recordings with a build of RecompArch
and compares the pictures they make with the ones a known-good build made before.

Like Dolphin's FifoCI (it replays FIFO logs with each new build and shows which frames
changed), but local: the pictures never leave this computer (they are from the player's own
discs). A run's shots go next to a baseline; the first run of a test, or one with --update,
makes the baseline. Every later run reports, per shot, how many pixels changed, writes a
picture of where (changed pixels red over the new shot, darkened), and an HTML page with
the baseline, the new shot and the difference side by side.

Two kinds of test:
  tas   a TAS script (docs/tas.md) played on an installed game; its `shot NAME` lines are
        the pictures. Script waits are in guest time, but a game is not frame-exact from run
        to run (threads, audio), so animated scenes differ: take pictures where the screen
        holds still (a paused game, a still menu), and --tolerance sets how many changed
        pixels still pass (default 0.5 %). Put `wait 1` between the last `shot` and `quit`.
  fifo  a FIFO recording (docs/fifo.md) played back without the game; every Nth frame
        (--every, default 30) is a picture. A recording plays the same each time, so any
        changed pixel is a change in the renderer (default tolerance 0).

Usage:
  python tools/regress.py tas  --exe <RecompArch> --data <game install folder> --script <x.tas>
                               [--name N] [--seconds 300] [--nand <save folder to copy>]
  python tools/regress.py fifo --exe <RecompArch> --rec <file.rafifo | folder of them>
                               [--every 30] [--seconds 300]
  python tools/regress.py suite <suite.json> [--exe <RecompArch>]
  common options: [--work <folder>] (default <exe folder>/regress) [--update] [--tolerance P]
                  [--extra "<more program options>"] [--keep N] (old runs kept, default 5)

A suite file lists tests to run together, e.g. after every rebuild:
  { "exe": "build/dev-hub/out/RecompArch.exe",
    "tests": [ { "kind": "tas", "name": "melee_menus", "data": ".../games/Melee/game/GALE01",
                 "script": "tools/tas/melee_menus.tas" },
               { "kind": "fifo", "rec": "D:/fifo" } ] }
Relative paths in a suite file are from the suite file's folder.

Exit code: 0 all passed (or baselines made), 1 a test changed beyond its tolerance, 2 a test
could not run (no shots, the program failed, bad arguments).

Files (under --work): <test>/baseline/*.bmp, <test>/runs/<time>/ (shots, diff_*.bmp, log),
<test>/report.html (the last run), and report.html for the whole suite.
"""
import argparse
import html
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path


# ------------------------------------------------------------------ pictures (no packages needed)
def read_bmp(path):
    """(width, height, rows) of a 24- or 32-bit uncompressed BMP; rows top to bottom, each a
    bytes object of R, G, B triples. The program writes 24-bit bottom-up BMPs (renderer.cpp
    SaveTextureBMP); top-down (negative height) and 32-bit are read too."""
    data = Path(path).read_bytes()
    if data[:2] != b"BM" or len(data) < 54:
        raise ValueError(f"{path}: not a BMP file")
    offset = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    bpp, comp = struct.unpack_from("<HI", data, 28)
    if bpp not in (24, 32) or comp not in (0, 3):
        raise ValueError(f"{path}: a {bpp}-bit BMP (compression {comp}); only 24/32-bit uncompressed")
    top_down = h < 0
    h = abs(h)
    step = bpp // 8
    pitch = (w * step + 3) & ~3
    rows = []
    for y in range(h):
        start = offset + y * pitch
        src = data[start:start + w * step]
        if len(src) < w * step:
            raise ValueError(f"{path}: cut short")
        # B, G, R(, A) -> R, G, B
        out = bytearray(w * 3)
        out[0::3] = src[2::step]
        out[1::3] = src[1::step]
        out[2::3] = src[0::step]
        rows.append(bytes(out))
    if not top_down:
        rows.reverse()
    return w, h, rows


def write_bmp(path, w, h, rows):
    """A 24-bit bottom-up BMP from rows of R, G, B triples (top to bottom)."""
    pitch = (w * 3 + 3) & ~3
    pad = b"\0" * (pitch - w * 3)
    body = bytearray()
    for row in reversed(rows):
        bgr = bytearray(w * 3)
        bgr[0::3] = row[2::3]
        bgr[1::3] = row[1::3]
        bgr[2::3] = row[0::3]
        body += bgr + pad
    header = b"BM" + struct.pack("<IHHI", 54 + len(body), 0, 0, 54)
    info = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(body), 2835, 2835, 0, 0)
    Path(path).write_bytes(header + info + bytes(body))


def compare(base_path, new_path, diff_path=None, threshold=8):
    """How two pictures differ: a dict with changed (pixels where any channel differs by more
    than `threshold`, out of 255), total, max_delta, and same_size. With diff_path, writes the
    new picture darkened with the changed pixels in red (only when the sizes match)."""
    bw, bh, brows = read_bmp(base_path)
    nw, nh, nrows = read_bmp(new_path)
    if (bw, bh) != (nw, nh):
        return {"changed": nw * nh, "total": nw * nh, "max_delta": 255, "same_size": False,
                "size": f"{bw}x{bh} -> {nw}x{nh}"}
    changed = 0
    max_delta = 0
    diff_rows = [] if diff_path else None
    for brow, nrow in zip(brows, nrows):
        if brow == nrow:
            if diff_rows is not None:
                diff_rows.append(bytes(v // 3 for v in nrow))
            continue
        out = bytearray(v // 3 for v in nrow) if diff_rows is not None else None
        for x in range(nw):
            i = x * 3
            d = max(abs(brow[i] - nrow[i]), abs(brow[i + 1] - nrow[i + 1]), abs(brow[i + 2] - nrow[i + 2]))
            if d > max_delta:
                max_delta = d
            if d > threshold:
                changed += 1
                if out is not None:
                    out[i:i + 3] = b"\xff\x00\x00"
        if diff_rows is not None:
            diff_rows.append(bytes(out))
    if diff_path:
        write_bmp(diff_path, nw, nh, diff_rows)
    return {"changed": changed, "total": nw * nh, "max_delta": max_delta, "same_size": True}


# ------------------------------------------------------------------ running the program
def run_program(exe, args, cwd, seconds, log_path):
    """Runs the program (its output to log_path); False if it couldn't start or timed out."""
    cmd = [str(exe)] + args
    with open(log_path, "w", encoding="utf-8", errors="replace") as log:
        log.write("$ " + " ".join(f'"{a}"' if " " in a else a for a in cmd) + "\n")
        log.flush()
        try:
            p = subprocess.run(cmd, cwd=cwd, stdout=log, stderr=subprocess.STDOUT, timeout=seconds)
        except FileNotFoundError:
            log.write(f"cannot start {exe}\n")
            return False, "cannot start the program"
        except subprocess.TimeoutExpired:
            log.write(f"stopped after {seconds} s\n")
            return False, f"still running after {seconds} s (stopped)"
    # (a TAS `until` that timed out exits 3: the script didn't reach its pictures)
    if p.returncode != 0:
        return False, f"exit code {p.returncode}"
    return True, ""


def new_run_dir(test_dir, keep):
    """<test>/runs/<time>/, with the oldest runs beyond `keep` moved to <test>/runs/old/ (moved,
    not deleted: a player decides when pictures of their games go away)."""
    runs = test_dir / "runs"
    runs.mkdir(parents=True, exist_ok=True)
    # the oldest first out of the way, leaving room for this one (names sort by time:
    # <date>_<time>_<n>, n counting runs started in the same second)
    old = sorted(p for p in runs.iterdir() if p.is_dir() and p.name != "old")
    for p in old[:max(0, len(old) - (keep - 1))] if keep > 0 else []:
        (runs / "old").mkdir(exist_ok=True)
        shutil.move(str(p), str(runs / "old" / p.name))
    stamp = time.strftime("%Y%m%d_%H%M%S")
    n = 1
    while (runs / f"{stamp}_{n:02}").exists() or (runs / "old" / f"{stamp}_{n:02}").exists():
        n += 1
    d = runs / f"{stamp}_{n:02}"
    d.mkdir()
    return d


def run_tas(t, exe, run_dir):
    """Plays a TAS script; its shots end up in run_dir/shots."""
    nand = run_dir / "nand"
    if t.get("nand"):
        shutil.copytree(t["nand"], nand)   # (a copy: the run may write to its saves)
    else:
        nand.mkdir()
    args = ["--data", str(t["data"]), "--nobox", "--skip-launcher", "--tas", str(t["script"]),
            "--tas-out", str(run_dir), "--nand", str(nand), "--mute", "--scale", "1"] + t.get("extra", [])
    ok, why = run_program(exe, args, run_dir, t.get("seconds", 300), run_dir / "program.log")
    return ok, why, sorted((run_dir / "shots").glob("*.bmp"))


def run_fifo(t, exe, run_dir):
    """Plays a FIFO recording once, fast; every Nth frame is a shot (shot_NNNN.bmp in run_dir)."""
    args = ["--nobox", "--fifo-play", str(t["rec"]), "--fifo-loops", "1", "--fifo-fast", "--scale", "1",
            "--shots", str(t.get("every", 30))] + t.get("extra", [])
    ok, why = run_program(exe, args, run_dir, t.get("seconds", 300), run_dir / "program.log")
    shots = sorted(run_dir.glob("shot_*.bmp"))
    shots_dir = run_dir / "shots"
    shots_dir.mkdir(exist_ok=True)
    moved = []
    for s in shots:
        dst = shots_dir / s.name
        shutil.move(str(s), str(dst))
        moved.append(dst)
    return ok, why, moved


# ------------------------------------------------------------------ one test
def run_test(t, exe, work, update, keep):
    """Runs one test and compares it with its baseline. Returns its result dict."""
    name = t["name"]
    test_dir = work / name
    run_dir = new_run_dir(test_dir, keep)
    result = {"name": name, "kind": t["kind"], "run": str(run_dir), "shots": [], "status": "", "why": ""}
    ok, why, shots = (run_tas if t["kind"] == "tas" else run_fifo)(t, exe, run_dir)
    if not shots:
        result["status"] = "error"
        # (a TAS script's `shot` right before `quit` can be lost: the program ends before the
        # next frame is shown, which is when the picture is taken)
        result["why"] = why or ("no pictures were made (does the script have `shot` lines, with a `wait 1` "
                                "before `quit`?)" if t["kind"] == "tas" else "no pictures were made")
        return result
    if not ok:
        # (pictures came, but the run ended badly: compared anyway, and said)
        result["why"] = why
    baseline = test_dir / "baseline"
    tolerance = t.get("tolerance", 0.5 if t["kind"] == "tas" else 0.0)
    if update or not baseline.is_dir() or not any(baseline.glob("*.bmp")):
        if baseline.is_dir():
            # the old baseline kept next to the run that replaced it
            shutil.move(str(baseline), str(run_dir / "old_baseline"))
        baseline.mkdir(parents=True)
        for s in shots:
            shutil.copy2(s, baseline / s.name)
        result["status"] = "baseline"
        result["shots"] = [{"name": s.name, "status": "baseline"} for s in shots]
        return result
    worst = "pass"
    names = sorted({s.name for s in shots} | {b.name for b in baseline.glob("*.bmp")})
    for n in names:
        b, s = baseline / n, run_dir / "shots" / n
        entry = {"name": n}
        if not s.exists():
            entry.update(status="missing", note="not made this time")
            worst = "fail"
        elif not b.exists():
            entry.update(status="new", note="no baseline picture (run with --update to add it)")
        else:
            try:
                c = compare(b, s, run_dir / f"diff_{n}")
            except ValueError as e:
                entry.update(status="fail", note=str(e))
                worst = "fail"
                result["shots"].append(entry)
                continue
            pct = 100.0 * c["changed"] / max(1, c["total"])
            entry.update(changed=c["changed"], total=c["total"], percent=round(pct, 3), max_delta=c["max_delta"])
            if not c["same_size"]:
                entry.update(status="fail", note="size changed " + c["size"])
                worst = "fail"
            elif c["changed"] == 0:
                entry["status"] = "same"
            elif pct <= tolerance:
                entry["status"] = "within"
            else:
                entry["status"] = "fail"
                worst = "fail"
        result["shots"].append(entry)
    result["status"] = worst
    write_test_report(test_dir, result, tolerance)
    return result


def rel(path, start):
    return os.path.relpath(path, start).replace(os.sep, "/")


def write_test_report(test_dir, result, tolerance):
    """test_dir/report.html: each shot's baseline, new picture and difference side by side."""
    run = Path(result["run"])
    out = [f"<!DOCTYPE html><meta charset=utf-8><title>{html.escape(result['name'])}</title>",
           "<style>body{font-family:sans-serif}img{width:320px;image-rendering:pixelated;margin:2px}"
           ".fail{color:#c00}.within{color:#a60}.same{color:#080}</style>",
           f"<h1>{html.escape(result['name'])}: {result['status']}</h1>",
           f"<p>run {html.escape(run.name)}; tolerance {tolerance} % of pixels. {html.escape(result['why'])}</p>"]
    for s in result["shots"]:
        note = s.get("note", "")
        if "percent" in s:
            note = f"{s['changed']} of {s['total']} pixels changed ({s['percent']} %), largest change {s['max_delta']}"
        out.append(f"<h3 class={s['status']}>{html.escape(s['name'])}: {s['status']}</h3><p>{html.escape(note)}</p>")
        pics = [test_dir / "baseline" / s["name"], run / "shots" / s["name"], run / f"diff_{s['name']}"]
        out.append("".join(f"<img src='{rel(p, test_dir)}' title='{t}'>" for p, t in
                           zip(pics, ("baseline", "this run", "changed pixels")) if p.exists()))
    (test_dir / "report.html").write_text("\n".join(out), encoding="utf-8")


# ------------------------------------------------------------------ command line
def tests_from_args(a):
    """The tests one `tas` or `fifo` command line asks for."""
    extra = a.extra.split() if a.extra else []
    if a.kind == "tas":
        # (absolute: the program runs in the run's own folder)
        t = {"kind": "tas", "data": Path(a.data).resolve(), "script": Path(a.script).resolve(), "seconds": a.seconds,
             "extra": extra, "name": a.name or Path(a.script).stem}
        if a.nand:
            t["nand"] = Path(a.nand).resolve()
        if a.tolerance is not None:
            t["tolerance"] = a.tolerance
        return [t]
    rec = Path(a.rec).resolve()
    files = sorted(rec.glob("*.rafifo")) if rec.is_dir() else [rec]
    tests = []
    for f in files:
        t = {"kind": "fifo", "rec": f, "every": a.every, "seconds": a.seconds, "extra": extra, "name": "fifo_" + f.stem}
        if a.tolerance is not None:
            t["tolerance"] = a.tolerance
        tests.append(t)
    return tests


def tests_from_suite(path):
    """The tests a suite file lists (relative paths from its folder), and its exe if it names one."""
    base = Path(path).resolve().parent
    suite = json.loads(Path(path).read_text(encoding="utf-8"))

    def p(v):
        return Path(v) if Path(v).is_absolute() else (base / v).resolve()
    tests = []
    for i, t in enumerate(suite.get("tests", [])):
        kind = t.get("kind")
        extra = t.get("extra", [])
        extra = extra.split() if isinstance(extra, str) else list(extra)
        if kind == "tas":
            e = {"kind": "tas", "data": p(t["data"]), "script": p(t["script"]), "extra": extra,
                 "name": t.get("name") or Path(t["script"]).stem, "seconds": t.get("seconds", 300)}
            if t.get("nand"):
                e["nand"] = p(t["nand"])
        elif kind == "fifo":
            rec = p(t["rec"])
            for f in (sorted(rec.glob("*.rafifo")) if rec.is_dir() else [rec]):
                e = {"kind": "fifo", "rec": f, "every": t.get("every", 30), "extra": extra,
                     "name": (t.get("name") or "fifo") + "_" + f.stem, "seconds": t.get("seconds", 300)}
                if "tolerance" in t:
                    e["tolerance"] = t["tolerance"]
                tests.append(e)
            continue
        else:
            raise SystemExit(f"{path}: test {i + 1} has kind {kind!r} (tas or fifo)")
        if "tolerance" in t:
            e["tolerance"] = t["tolerance"]
        tests.append(e)
    return tests, (p(suite["exe"]) if suite.get("exe") else None)


def write_suite_report(work, results):
    """work/report.html: one line per test, linking its own report."""
    out = ["<!DOCTYPE html><meta charset=utf-8><title>RecompArch regression</title>",
           "<style>body{font-family:sans-serif}.fail,.error{color:#c00}.pass{color:#080}</style>",
           f"<h1>RecompArch regression, {time.strftime('%Y-%m-%d %H:%M')}</h1><ul>"]
    for r in results:
        changed = sum(1 for s in r["shots"] if s.get("status") in ("fail", "missing"))
        link = f"<a href='{html.escape(r['name'])}/report.html'>{html.escape(r['name'])}</a>"
        out.append(f"<li class={r['status']}>{link}: {r['status']} ({len(r['shots'])} pictures"
                   f"{f', {changed} changed' if changed else ''}) {html.escape(r['why'])}</li>")
    out.append("</ul>")
    (work / "report.html").write_text("\n".join(out), encoding="utf-8")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter, epilog=__doc__.split("\n\n", 1)[1])
    sub = ap.add_subparsers(dest="kind", required=True)

    def common(p):
        p.add_argument("--exe", help="the RecompArch program to test")
        p.add_argument("--work", help="where baselines, runs and reports go (default <exe folder>/regress)")
        p.add_argument("--update", action="store_true", help="make this run the new baseline")
        p.add_argument("--tolerance", type=float, help="percent of pixels that may change and still pass")
        p.add_argument("--extra", help="more program options, e.g. \"--backend vulkan\"")
        p.add_argument("--keep", type=int, default=5, help="runs kept per test (older ones go to runs/old)")
        p.add_argument("--seconds", type=int, default=300, help="longest a run may take")
    t = sub.add_parser("tas", help="a TAS script on an installed game")
    common(t)
    t.add_argument("--data", required=True, help="the game's install folder (games/<Name>/game/<ID> in the hub)")
    t.add_argument("--script", required=True, help="the TAS script (its `shot` lines are the pictures)")
    t.add_argument("--name", help="the test's name (default the script's)")
    t.add_argument("--nand", help="a save folder to start from (copied for each run)")
    f = sub.add_parser("fifo", help="FIFO recordings, without the game")
    common(f)
    f.add_argument("--rec", required=True, help="a .rafifo file or a folder of them")
    f.add_argument("--every", type=int, default=30, help="a picture every N frames")
    s = sub.add_parser("suite", help="the tests a suite file lists")
    common(s)
    s.add_argument("suite", help="the suite file (.json)")
    a = ap.parse_args(argv)

    if a.kind == "suite":
        tests, suite_exe = tests_from_suite(a.suite)
        exe = Path(a.exe) if a.exe else suite_exe
        for t in tests:
            if a.tolerance is not None:
                t["tolerance"] = a.tolerance
            if a.extra:
                t["extra"] = t.get("extra", []) + a.extra.split()
    else:
        tests = tests_from_args(a)
        exe = Path(a.exe) if a.exe else None
    if not exe or not exe.exists():
        print(f"no program to test: {exe or 'give --exe'}", file=sys.stderr)
        return 2
    if not tests:
        print("no tests (a folder without .rafifo files?)", file=sys.stderr)
        return 2
    work = Path(a.work) if a.work else exe.resolve().parent / "regress"
    work.mkdir(parents=True, exist_ok=True)
    exe = exe.resolve()
    results = []
    for t in tests:
        print(f"{t['name']}: running...", flush=True)
        r = run_test(t, exe, work, a.update, a.keep)
        results.append(r)
        changed = [s["name"] for s in r["shots"] if s.get("status") in ("fail", "missing")]
        print(f"{t['name']}: {r['status']} ({len(r['shots'])} pictures"
              f"{'; changed: ' + ', '.join(changed) if changed else ''}) {r['why']}".rstrip(), flush=True)
    write_suite_report(work, results)
    print(f"report: {work / 'report.html'}")
    if any(r["status"] == "error" for r in results):
        return 2
    return 1 if any(r["status"] == "fail" for r in results) else 0


if __name__ == "__main__":
    sys.exit(main())
