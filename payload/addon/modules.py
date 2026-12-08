#!/usr/bin/env python3
"""The add-on modules (TASK-151; on the code lines since TASK-152): which files of a setup belong to VR and to co-op.
Standard library only; used by make_addon.py (which files a package carries) and addon_install.py (titles, order).

The player installs either add-on, or both one after the other in any order, into their own TotK Recomp folder (Saito,
2026-12-03). A setup made for that folder is upstream's setup + the core + every installed module's files; its own installer
then compiles the whole runtime on the player's PC (no library ships: Saito, 2026-12-03) and rebuilds the game.

Which file is whose comes from the code lines (tools/lines/lines.py, shipped beside this file in a package): the add-ons are
built from builds/addons.toml (core + coop + vr). A module missing from a setup simply lacks its files, and with them its
patch sets (recomp/patches-v143.d/<line>.txt), settings block (totk.ini.d/<line>.ini) and notices; build_game.py compiles
with RT_NO_VR / RT_NO_COOP and the core's vr_off.c / coop_off.c answer "off". Two add-on rules on top of the lines:
  - files only a built setup has (the server, astcenc, the launchers) are co-op's;
  - installer/lines/ ships in both packages (core), so a module's install steps run in every setup and take their own output
    away from an install whose module is gone.
Both add-ons carry the same core; a rebuild takes the newest core of the installed add-ons (ADDON.json "core"). Patch-page
slots: lines.SLOTS, checked by make_addon.py at release time.
"""
import re
import sys
from pathlib import Path, PurePosixPath

_here = Path(__file__).resolve().parent
for _d in (_here, _here.parents[1] / 'lines'):   # a package: lines.py beside this file; the source tree: tools/lines/
    if (_d / 'lines.py').is_file():
        sys.path.insert(0, str(_d))
        break
import lines  # noqa: E402

MODULES = {
    'coop': {'title': 'TotK Recomp Multiplayer'},
    'vr': {'title': 'VR for TotK Recomp'},
}
ORDER = ('vr', 'coop')   # the order modules are laid over the core (their files never overlap)
# files only a built setup has (rebuild_install_051.sh / setup_coop.sh make them): co-op's
SETUP_COOP = re.compile(r'^(bin/totk-coop-server(\.exe)?|bin/astcenc(\.exe)?|licenses/astcenc-LICENSE\.txt|totk-coop|'
                        r'totk-coop-launcher|totk-coop-server-view)$')
BOTH = re.compile(r'^installer/lines/')   # every module's install steps, in both packages (see above)


def owner(rel):
    """The module a setup-relative path belongs to, None for the core, or the name of a line that is no add-on (a setup
    made from a list with more lines: make_addon.py leaves such files out)."""
    rel = PurePosixPath(rel).as_posix()
    if SETUP_COOP.match(rel):
        return 'coop'
    if BOTH.match(rel):
        return None
    w = lines.owner(rel)
    return None if w == 'core' else w


def slots(root):
    """lines.slots of the runtime sources under root (a setup or a tree)."""
    root = Path(root)
    files = [f.relative_to(root).as_posix() for f in sorted((root / 'runtime').rglob('*')) if f.is_file()]
    return lines.slots(files, lambda p: (root / p).read_text(encoding='utf-8', errors='replace'))

if __name__ == '__main__':
    import sys
    for a in sys.argv[1:]:
        print(a, owner(a))
