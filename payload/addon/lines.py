#!/usr/bin/env python3
"""The code lines (TASK-152): which line every file of the tree belongs to. Standard library only.

Saito, 2026-12-03: co-op, VR and every other mod are separate lines; they are merged only for our own play builds, from a
written list (builds/<name>.toml, tools/builds/assemble.py). One repository (the share's src), one branch per line:

    upstream v0.5.2
      └─ line/core   upstream + only the shared hook layer: one-line calls into the lines (runtime/line_hooks.h,
           │         runtime/vk_line_hooks.h), the "line absent" stand-ins (runtime/*_off.c), the settings rows of
           │         runtime/cfg.c, the joins of the lines' fragments (installer/lines/, steps.joined_patches,
           │         ini.example_text, tools/join_notices.py), the build tooling (tools/lines, tools/builds,
           │         tools/coop/addon, tools/coop/rebuild_install_051.sh ...)
           ├─ line/coop  only co-op's files
           ├─ line/vr    only VR's files
           ├─ line/qol   only Saito QoL's files
           └─ line/gyro  only the mouse / Steam Frame gyro's files (Saito's solo build)

A line adds or changes only files it owns (check_line); hook changes go to core first. Lines never share a file, so any
set of them merges without conflicts. Every file not matched below is core.
"""
import re
from pathlib import PurePosixPath

LINES = {
    'coop': [
        # runtime: the co-op code, what only co-op uses, its headers (the core's calls go through line_hooks.h /
        # vk_line_hooks.h; char_model.h and coop_player.h are core: the stand-ins in coop_off.c need their types)
        r'runtime/coop(?!_off\.c$|_player\.h$)[^/]*\.(c|inc|h)', r'runtime/ui/coop[^/]*\.cpp',
        r'runtime/char_model\.c', r'runtime/game_flags\.c', r'runtime/game_gear\.c', r'runtime/hit_hook\.c',
        r'runtime/player_read\.c', r'runtime/vk_occl\.c',
        # installer, fragments, notices, release tooling, tests
        r'installer/lines/coop/.*', r'recomp/patches-v\d+\.d/coop\.txt', r'totk\.ini\.d/coop\.ini',
        r'THIRD_PARTY_NOTICES\.d/coop\.md', r'tools/release\.d/coop\.py', r'tests/coop_[^/]*',
        # tools: the character models, the peer pack, the server, astcenc, test inputs, the launcher
        r'tools/char_model\.py', r'tools/build_coop_peer\.py', r'tools/bindrot\.py', r'tools/bfres\.py', r'tools/byml\.py',
        r'tools/byml_rw\.py', r'tools/txtg\.py', r'tools/link_figure\.py', r'tools/build_astcenc\.py',
        r'tools/build_coop_server\.py', r'tools/mingw_cross\.py', r'tools/input/(?!load_save\.txt$).*',
        r'tools/coop/(?!addon/|rebuild_install_051\.sh$|rebuild_install\.sh$|setup_tools\.py$|build_win_runtime\.sh$).*',
        r'server/.*', r'docs/coop[^/]*\.md',
    ],
    'vr': [
        r'runtime/vk_xr[^/]*\.(c|h)', r'runtime/vr_(?!off\.c$)[^/]*\.(c|h)', r'runtime/ui/vr[^/]*\.cpp', r'runtime/openxr/.*',
        r'installer/lines/vr/.*', r'recomp/patches-v\d+\.d/vr\.txt', r'totk\.ini\.d/vr\.ini', r'docs/settings\.d/vr\.md',
        r'THIRD_PARTY_NOTICES\.d/vr\.md', r'tools/release\.d/vr\.py', r'tests/vr_[^/]*', r'docs/vr\.md',
    ],
    'qol': [
        r'runtime/qol(?!_off\.c$)[^/]*\.(c|h)', r'runtime/ui/qol[^/]*\.cpp', r'installer/lines/qol/.*',
        r'recomp/patches-v\d+\.d/qol\.txt', r'totk\.ini\.d/qol\.ini', r'docs/settings\.d/qol\.md', r'tests/qol_[^/]*',
    ],
    'gyro': [
        r'runtime/gyro(?!_off\.c$)[^/]*\.(c|h)', r'installer/lines/gyro/.*', r'totk\.ini\.d/gyro\.ini', r'docs/settings\.d/gyro\.md',
        r'tests/gyro_[^/]*',
    ],
}
NAMES = ('core',) + tuple(LINES)
# Patch-page slots (TASK-151, by line since TASK-152): the host functions on the 4 KiB page after main (RT_PATCH_PAGE + offset in
# the runtime sources, 0x10 apart; below 0x400 is the page's data). No offset is used by two lines, and each lies in its line's
# ranges (slots(), check.py). The slots taken before TASK-151 stay where they are (they interleave, never collide); new ones go
# into each line's free block: co-op 0x7d0..0xbf0, VR 0xc00..0xd20, core 0xe60..0xe90, QoL 0xea0..0xec0, gyro 0xed0..0xef0.
SLOTS = {   # line: [(first, last)] inclusive
    'core': [(0xe60, 0xe90), (0xf50, 0xff0)],
    'coop': [(0x400, 0x7c0), (0x7d0, 0xbf0), (0xda0, 0xdb0), (0xe30, 0xe30), (0xf20, 0xf20)],
    'vr': [(0xc00, 0xd20), (0xd30, 0xd90), (0xdc0, 0xdc0), (0xf00, 0xf10), (0xf30, 0xf40)],
    'qol': [(0xdd0, 0xe20), (0xe40, 0xe50), (0xea0, 0xec0)],
    'gyro': [(0xed0, 0xef0)],
}
_RX = {n: re.compile('^(' + '|'.join(p) + ')$') for n, p in LINES.items()}


def owner(rel):
    """The line a tree-relative path belongs to: 'core' when no line claims it. Raises ValueError if two lines do."""
    rel = PurePosixPath(rel).as_posix()
    hits = [n for n, rx in _RX.items() if rx.match(rel)]
    if len(hits) > 1:
        raise ValueError(f'{rel} is claimed by lines {hits}')
    return hits[0] if hits else 'core'


def core_includes(files, read):
    """Core files that #include a line's header: [(core file, header, its line)]. files: tree-relative paths;
    read(path) -> text. A core file may only reach a line through the hook headers."""
    owned = {PurePosixPath(f).name: owner(f) for f in files if f.endswith(('.h', '.inc')) and owner(f) != 'core'}
    bad = []
    for f in files:
        if owner(f) != 'core' or not f.startswith('runtime/') or not f.endswith(('.c', '.cpp', '.h', '.inc')):
            continue
        for h in re.findall(r'^\s*#\s*include\s+"([^"]+)"', read(f), re.M):
            if PurePosixPath(h).name in owned:
                bad.append((f, h, owned[PurePosixPath(h).name]))
    return bad


def slots(files, read):
    """Every RT_PATCH_PAGE + offset in the runtime sources of files (tree-relative paths; read(path) -> text): raises
    ValueError when two lines share an offset, or one lies outside its line's SLOTS. Returns {line: sorted offsets}."""
    used = {}
    for f in files:
        if not f.startswith('runtime/') or not f.endswith(('.c', '.h', '.cpp', '.inc')):
            continue
        w = owner(f)
        for m in re.finditer(r'RT_PATCH_PAGE\s*\+\s*(0x[0-9a-fA-F]+)', read(f)):
            used.setdefault(int(m.group(1), 16), set()).add((w, PurePosixPath(f).name))
    bad = []
    for o, ws in sorted(used.items()):
        names = {w for w, _ in ws}
        if len(names) > 1:
            bad.append(f'{o:#x} used by {sorted(ws)}')
        for w in names:
            if not any(a <= o <= b for a, b in SLOTS[w]):
                bad.append(f'{o:#x} ({w}, {sorted(n for x, n in ws if x == w)}) is outside {w}\'s slots')
    if bad:
        raise ValueError('patch-page slots: ' + '; '.join(bad))
    out = {}
    for o, ws in used.items():
        for w, _ in ws:
            out.setdefault(w, set()).add(o)
    return {w: sorted(v) for w, v in out.items()}
