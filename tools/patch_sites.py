# SPDX-License-Identifier: GPL-3.0-or-later
"""Instructions a game patches while it plays, which the recompiled code checks at run time.

  RECOMP_GAME=<game> python tools/patch_sites.py <game id>   lists the release's sites

Some mods load plugins that hook the game's code while it runs: Project+'s Syringe writes a
branch to a hook's trampoline over an instruction of main.dol or of a code module, then
invalidates the instruction cache. Recompiled code can't see that write, so at each such
"patch site" tools/recomp.py makes the code compare the instruction in memory with the one
it was built from; when they differ, the interpreter runs the patched one (and the hook it
branches to) until the code comes back to the next instruction (runtime/cpu/cpu.cpp
ppc_patch_site). In a module the site is also left out of the module's hash
(tools/rel_modules.py), so the patched module still counts as the recompiled one.

Where the sites come from:
  recipe.json "patch_sites"     ["80026db4", "sora_menu_sel_char:81014c2c", ...]: main.dol
                                addresses, or <module>:<stand-in address> (the address the
                                module is recompiled at, tools/rel_modules.py)
  recomp_discovered.txt         "<address> patch word=<word> [module=<name>]" lines the
                                program writes when it sees a patch it doesn't check yet
                                (runtime/cpu/discovered.cpp; the player is told to rebuild)
A site costs one compare where it is, and nothing when the game doesn't patch it.

A plugin may also call the rest of a function it hooked, entering a module in the middle of
a function: module_entries() lists those places (recipe "module_entries", the program's
"<address> entry module=<name>" lines), which tools/rel_modules.py makes function starts.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def _parse(entry):
    """(module name or None, address) of a recipe entry."""
    mod, _, a = entry.rpartition(':')
    return (mod or None), int(a, 16)


def discovered_files(region):
    """The program's recomp_discovered.txt for this release (install, or next to a disc image's
    development program)."""
    from recipes import ROOT
    out = []
    if region.data_dir():
        out.append(os.path.join(region.data_dir(), 'recomp_discovered.txt'))
    out.append(os.path.join(ROOT, 'out', f'recomp_discovered_{region.game_id}.txt'))
    return [p for p in out if os.path.exists(p)]


def load(region, config=None):
    """{None: main.dol addresses, module name: stand-in addresses} of one release (config:
    the recipe, default the selected game's)."""
    if config is None:
        from game_config import CONFIG as config
    sites = {}
    for e in config.get('patch_sites') or []:
        mod, a = _parse(e)
        sites.setdefault(mod, set()).add(a)
    for path in discovered_files(region):
        for line in open(path, errors='replace'):
            parts = line.split()
            if line.startswith('#') or len(parts) < 2 or parts[1] != 'patch':
                continue
            try:
                a = int(parts[0], 16)
            except ValueError:
                continue
            mod = next((p[7:] for p in parts[2:] if p.startswith('module=')), None)
            sites.setdefault(mod, set()).add(a)
    return sites


def module_entries(region, config=None):
    """{module name: stand-in addresses} other code enters a module at, in the middle of
    one of its functions (a plugin calling the rest of a function it hooked): recipe.json
    "module_entries" (["<module>:<stand-in address>", ...]) and the program's "<address>
    entry module=<name>" lines. tools/rel_modules.py makes them function starts."""
    if config is None:
        from game_config import CONFIG as config
    out = {}
    for e in config.get('module_entries') or []:
        mod, a = _parse(e)
        if mod:
            out.setdefault(mod, set()).add(a)
    for path in discovered_files(region):
        for line in open(path, errors='replace'):
            parts = line.split()
            if line.startswith('#') or len(parts) < 3 or parts[1] != 'entry':
                continue
            mod = next((p[7:] for p in parts[2:] if p.startswith('module=')), None)
            try:
                if mod:
                    out.setdefault(mod, set()).add(int(parts[0], 16))
            except ValueError:
                pass
    return out


def module_data(config=None):
    """{module name: stand-in addresses} of words in a module's code that a code list keeps
    data in (recipe "module_data", ["<module>:<stand-in address>", ...]): tools/rel_modules.py
    leaves them out of the module's hash (no check in the code: nothing runs there)."""
    if config is None:
        from game_config import CONFIG as config
    out = {}
    for e in config.get('module_data') or []:
        mod, a = _parse(e)
        if mod:
            out.setdefault(mod, set()).add(a)
    return out


def runtime_text(sites):
    """The list the program gets (PPCRegionCode::patchSites): "<address>" or
    "<module> <address>" lines, so it doesn't tell the player about sites the build checks."""
    lines = [f'{a:08x}' for a in sorted(sites.get(None, ()))]
    lines += [f'{m} {a:08x}' for m in sorted(k for k in sites if k) for a in sorted(sites[m])]
    return '\n'.join(lines)


def main():
    if len(sys.argv) < 2 or sys.argv[1] in ('-h', '--help'):
        print(__doc__)
        return
    from regions import by_id
    print(runtime_text(load(by_id(sys.argv[1]))) or '(none)')


if __name__ == '__main__':
    main()
