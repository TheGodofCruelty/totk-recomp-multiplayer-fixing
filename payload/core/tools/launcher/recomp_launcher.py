#!/usr/bin/env python3
"""recomp_launcher.py: the TotK Recomp Launcher window (TASK-163, Saito 2026-12-04; the co-op launcher of PROP-012 / TASK-153
before). Every build has it (the core line): profiles, Play, and a mode per profile.

    totk-recomp-launcher                 the window
    totk-recomp-launcher --selftest      build the window, print the controls it shows and the selected profile's command
                                         line, close by itself
    totk-recomp-launcher --dry-run       Play prints the command line instead of running it
    totk-recomp-launcher --config FILE   another settings file (two windows on one PC for a pair test: one each)

Modes (radio buttons, remembered per profile):
  Solo (no co-op)  the game exactly as without co-op (Saito 2026-12-04: "solo should boot up like the game has no coop"):
                   solo_play.py starts <install>/totk --profile <the profile> with no TOTK_COOP* variable, so no co-op code
                   runs (runtime/coop.c start_thread returns at once without TOTK_COOP), the beaten list and the rewards
                   ledger are neither read nor written; only the slot backups (<profile>/coop-backups/, launcher side) are made.
                   A profile without a save starts the game's own new game (with the prologue).
  Host / Join      co-op (coop_play.py, through the co-op line's tools/coop/launcher_coop.py): only when the setup has the
                   co-op line and the install has co-op (coop_installed()).
The "Launch in VR" tick box adds --vr to the game's arguments in every mode; it shows only when the install has VR
(vr_installed()). A build with neither co-op nor VR gets profiles, Solo and Play.

Profiles (one per save; "groups" in the settings file, kept from the co-op launcher so nothing moves, Saito 2026-12-04): each
is a game profile folder (the game's --profile: the save, and in co-op its beaten list coop-beaten.txt and its slot backups
coop-backups/). With co-op a profile also remembers its character (TOTK_COOP_CHARACTER, co-op only) and the addresses it
joined. A co-op profile played solo keeps working in co-op: what was done solo is part of the save, and the next join's
catch-up shares it like any save's progress (Saito 2026-12-04: "counts, no note").

Where things live (unchanged from the co-op launcher; Windows, TASK-150: %APPDATA%\\totk-coop-launcher.json and
%LOCALAPPDATA%\\totk-coop\\ instead):
  ~/.config/totk-coop-launcher.json        the profiles ("groups") and the settings (player name, install, port, extra env,
                                           game args)
  ~/.local/share/totk-coop/groups/<id>/    profile/ of a profile made here (an imported one points at its own folder
                                           instead; that is never moved or deleted by the launcher)
  ~/.local/share/totk-coop/trash/          deleted profiles made here (moved, not removed)
The first start imports the existing co-op setup (~/.config/totk-coop.json: the profile remembered for the install) as the
first profile, without touching its folder.
"""
import json, os, re, shlex, shutil, signal, struct, subprocess, sys, threading, time, queue
from pathlib import Path

import tkinter as tk
from tkinter import filedialog, messagebox, simpledialog, ttk

HERE = Path(__file__).resolve().parent
SETUP = HERE.parent.parent                          # the setup (or source tree): tools/launcher/ is two levels down
SOLO_PLAY = HERE / 'solo_play.py'
COOP_DIR = SETUP / 'tools' / 'coop'
SUN_VALLEY = SETUP / 'installer' / 'vendor' / 'sv_ttk' / 'sv.tcl'
TITLE = 'TotK Recomp Launcher'
WIN = os.name == 'nt'
if WIN:   # TASK-150: Windows' own places (Roaming for settings, Local for the profiles)
    CONF = Path(os.environ.get('APPDATA') or Path.home()) / 'totk-coop-launcher.json'
    OLD_CONF = Path(os.environ.get('APPDATA') or Path.home()) / 'totk-coop.json'
    DATA = Path(os.environ.get('LOCALAPPDATA') or Path.home()) / 'totk-coop'
else:
    CONF = Path.home() / '.config' / 'totk-coop-launcher.json'
    OLD_CONF = Path.home() / '.config' / 'totk-coop.json'   # coop_play.py's own settings
    DATA = Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share') / 'totk-coop'
LOG_LINES = 3000
VR_LABEL = 'Launch in VR (SteamVR should be open first)'
SOLO_LABEL = 'Solo (no co-op)'
# VR foveation (vk_xr.c, rows vr_foveation / vr_foveation_strength), per profile, shown while "Launch in VR" is ticked:
# handed to the game as TOTK_VR_FOVEATION / TOTK_VR_FOVEATION_STRENGTH (an entry in the extra environment wins)
FOV_LABEL = 'Foveated rendering:'
FOV_MODES = [('off', 'Off'), ('fixed', 'Fixed (lens centre)'), ('eye', 'Eye-tracked')]
FOV_STRENGTHS = [('light', 'Light'), ('balanced', 'Balanced'), ('strong', 'Strong')]
# The install's "TotK VR" shortcut (installer/lines/vr VR_SHORTCUT): the installer's VR step makes it with --vr and takes it
# away again without it (VR off, the VR add-on removed), so its presence is the installer's own test for a VR install
# (installer/lines/vr vr_set_up). The launcher can't import the VR line's installer code (a setup may lack it).
VR_SHORTCUT = 'TotK VR.lnk' if WIN else 'TotK VR.desktop'
PIC_H = 170   # the character picture's height in pixels
PIC_W = 150

# The co-op line's part of the window (Host/Join command line, characters, addresses, pictures): only in a setup with the
# co-op line (TASK-152: tools/coop/ is co-op's). None without it.
coop = None
if (COOP_DIR / 'launcher_coop.py').is_file():
    sys.path.insert(0, str(COOP_DIR))
    try:
        import launcher_coop as coop
    except ImportError as _e:   # a broken co-op part must not take Solo away
        print(f'{TITLE}: co-op part not loaded ({_e}): Solo only', file=sys.stderr)
        coop = None


# ---------------------------------------------------------------- data (no Tk here: --selftest and tests use it)

def load_json(p):
    try:
        return json.loads(Path(p).read_text())
    except (OSError, ValueError):
        return {}


def save_conf(c):
    CONF.parent.mkdir(parents=True, exist_ok=True)
    tmp = CONF.with_suffix('.tmp')
    tmp.write_text(json.dumps(c, indent=1))
    tmp.replace(CONF)


def slug(name, taken):
    base = re.sub(r'[^a-z0-9]+', '-', name.lower()).strip('-') or 'profile'
    s, n = base, 2
    while s in taken:
        s, n = f'{base}-{n}', n + 1
    return s


def save_user_dir(profile):
    """<profile>/save/<uid hex> (coop_session.py save_user_dir), or None."""
    up = Path(profile) / 'account.uid'
    try:
        lo, hi = struct.unpack('<QQ', up.read_bytes()[:16])
    except (OSError, struct.error):
        return None
    return Path(profile) / 'save' / f'{hi:016x}{lo:016x}'


def slots(profile):
    """[(mtime, slot name)] of the profile's save slots, newest first."""
    u = save_user_dir(profile)
    out = []
    if u and u.is_dir():
        for d in u.iterdir():
            p = d / 'progress.sav'
            if d.name.startswith('slot_') and p.is_file():
                out.append((p.stat().st_mtime, d.name))
    return sorted(out, reverse=True)


def backups(profile, player):
    """Slot backups made for this player in the profile's coop-backups/ (coop_session.py in co-op, solo_play.py solo)."""
    d = Path(profile) / 'coop-backups'
    try:
        return sorted(x.name for x in d.iterdir() if x.name.endswith('-slot-' + player))
    except OSError:
        return []


def beaten_count(profile):
    """The save's own co-op beaten list (coop-beaten.txt in the profile)."""
    try:
        return sum(1 for l in open(Path(profile) / 'coop-beaten.txt') if l.strip() and not l.startswith('#'))
    except OSError:
        return 0


def owned(group, key):
    """True when the profile's folder was made by the launcher (under DATA/groups): only those are ever moved or deleted."""
    try:
        return Path(group[key]).resolve().is_relative_to((DATA / 'groups').resolve())
    except (KeyError, OSError, ValueError):
        return False


def first_run(c):
    """Defaults, and the existing coop_play.py setup imported as the first profile (folders left where they are)."""
    old = load_json(OLD_CONF)
    c.setdefault('player', old.get('player', os.environ.get('USER') or os.environ.get('USERNAME') or 'player'))
    c.setdefault('install', old.get('install', ''))
    c.setdefault('port', str(old.get('port', '5578')))
    c.setdefault('env', '')
    c.setdefault('game_args', '')
    c.setdefault('groups', [])
    if not c['groups'] and old.get('install'):
        prof = (old.get('profiles') or {}).get(old['install']) or old.get('profile')
        if prof and Path(prof).is_dir():
            c['groups'].append({'id': 'imported', 'name': 'Imported profile', 'profile': prof, 'character': 'tulin',
                                'mode': 'join', 'peer': '', 'recent': []})
            c['last'] = 'imported'
    return c


def new_group(c, name, character, mode='host'):
    """A profile made here: its own empty profile folder (the game, or coop_play.py --new-game, fills it)."""
    gid = slug(name, {g['id'] for g in c['groups']})
    base = DATA / 'groups' / gid
    (base / 'profile').mkdir(parents=True, exist_ok=True)
    g = {'id': gid, 'name': name, 'profile': str(base / 'profile'), 'character': character,
         'mode': mode, 'peer': '', 'recent': []}
    c['groups'].append(g)
    return g


def duplicate_group(c, src, name):
    """A copy of a profile: its folder (the save, with its beaten list and backups) in a new folder of its own."""
    g = new_group(c, name, src.get('character', ''))
    shutil.rmtree(g['profile'])
    shutil.copytree(src['profile'], g['profile'], ignore=shutil.ignore_patterns('*.log'))
    g['mode'], g['peer'], g['recent'] = src.get('mode', 'host'), src.get('peer', ''), list(src.get('recent', []))
    g['vr'] = bool(src.get('vr'))
    for k in ('foveation', 'foveation_strength'):
        if k in src:
            g[k] = src[k]
    return g


def delete_group(c, g):
    """Forget a profile; its folders move to the trash only when the launcher made them (imported ones stay untouched)."""
    if owned(g, 'profile'):
        DATA.joinpath('trash').mkdir(parents=True, exist_ok=True)
        shutil.move(str(Path(g['profile']).parent), str(DATA / 'trash' / f"{g['id']}-{time.strftime('%Y%m%d-%H%M%S')}"))
    c['groups'].remove(g)


def addon_modules(install):
    """The add-on record's modules (<install>/addons/modules.json, TASK-151 addon_install.py write_modules), or None when the
    install has no readable record (our own builds: no addons/)."""
    try:
        mods = json.loads((Path(install) / 'addons' / 'modules.json').read_text(encoding='utf-8')).get('modules')
        return mods if isinstance(mods, dict) else None
    except (OSError, ValueError, AttributeError, TypeError):
        return None


def vr_installed(install):
    """True when the install has VR (TASK-153): the add-on record lists module vr, or the install has the TotK VR shortcut
    (internal --vr builds have no addons/)."""
    if not install:
        return False
    mods = addon_modules(install)
    if mods is not None and 'vr' in mods:
        return True
    try:
        return (Path(install) / VR_SHORTCUT).is_file()
    except (OSError, ValueError):
        return False


def coop_installed(install):
    """True when Host/Join can be offered: the setup has the co-op line (coop: tools/coop/launcher_coop.py loaded) and the
    install has co-op: the add-on record lists module coop, or, without a record (our own builds, made from this setup),
    the setup's co-op line is the install's."""
    if coop is None or not install:
        return False
    mods = addon_modules(install)
    return 'coop' in mods if mods is not None else True


def modes(install):
    """The modes this install offers, in the window's order."""
    return ('host', 'join', 'solo') if coop_installed(install) else ('solo',)


def mode_of(g, install):
    """The profile's remembered mode, or Solo when the install doesn't offer it (co-op removed, a build without co-op)."""
    m = g.get('mode') or ('host' if coop_installed(install) else 'solo')
    return m if m in modes(install) else 'solo'


def game_args(c, g, vr_ok):
    """The game's extra arguments for a session of this profile: the settings' "Extra game arguments", plus --vr once when the
    profile's "Launch in VR" is ticked and the install has VR (vr_ok). An old --vr typed into the extra arguments stays."""
    extra = c.get('game_args', '') or ''
    if g.get('vr') and vr_ok and '--vr' not in shlex.split(extra):
        extra = (extra + ' --vr').strip()
    return extra


def player_name(c):
    return (c.get('player') or '').strip() or 'player'


def command(c, g, mode, peer='', vr_ok=False):
    """The command line for a session of this profile: solo_play.py for Solo, the co-op line's coop_play.py for Host/Join."""
    args = game_args(c, g, vr_ok)
    if mode == 'solo':
        cmd = [sys.executable, '-u', '-I', str(SOLO_PLAY), '--install', c['install'], '--profile', g['profile'],
               '--player', player_name(c)]
        if args:
            cmd += ['--game-args', args]
    else:
        if coop is None:
            raise ValueError(f'{mode}: this setup has no co-op')
        cmd = coop.command(c, g, mode == 'host', peer, args, new=not slots(g['profile']))
    if WIN and '--stop-on-stdin' not in cmd:   # TASK-150: Stop goes over stdin (no SIGINT to another process on Windows)
        cmd.append('--stop-on-stdin')
    return cmd


def fov_env(g, vr_ok):
    """The profile's VR foveation for the game (only in VR): {} when the profile is not launched in VR."""
    if not (g and g.get('vr') and vr_ok):
        return {}
    m = g.get('foveation') if g.get('foveation') in dict(FOV_MODES) else 'off'
    st = g.get('foveation_strength') if g.get('foveation_strength') in dict(FOV_STRENGTHS) else 'balanced'
    return {'TOTK_VR_FOVEATION': m, 'TOTK_VR_FOVEATION_STRENGTH': st}


def session_env(c, mode, g=None, vr_ok=False):
    """The environment of a session: this one plus the profile's VR foveation (fov_env) and the settings' extra environment
    (which wins); Solo drops every TOTK_COOP* variable (solo_play.py drops them again), so nothing co-op runs even when the
    extra environment names one."""
    env = dict(os.environ, **fov_env(g, vr_ok))
    env.update(parse_env(c.get('env')))
    if mode == 'solo':
        env = {k: v for k, v in env.items() if not k.startswith('TOTK_COOP')}
    return env


def parse_env(text):
    env = {}
    for word in shlex.split(text or ''):
        if '=' in word:
            k, v = word.split('=', 1)
            env[k] = v
    return env


# ---------------------------------------------------------------- the window

class Launcher:
    def __init__(self, root, conf, dry_run=False):
        self.root, self.c, self.dry_run = root, conf, dry_run
        self.proc, self.lines = None, queue.Queue()
        root.title(TITLE + ('' if CONF.name == 'totk-coop-launcher.json' else f' ({CONF.stem})'))
        root.minsize(620, 520)
        if SUN_VALLEY.is_file():
            try:
                root.tk.call('source', str(SUN_VALLEY))   # Sun Valley, as the installer window (installer/gui.py)
                ttk.Style(root).theme_use('sun-valley-dark')   # its <<ThemeChanged>> sets the Tk palette to match
            except tk.TclError:
                pass
        f = ttk.Frame(root, padding=14)
        f.pack(fill='both', expand=True)
        f.columnconfigure(1, weight=1)

        ttk.Label(f, text='Profile').grid(row=0, column=0, sticky='w')
        self.group_var = tk.StringVar()
        self.group_box = ttk.Combobox(f, textvariable=self.group_var, state='readonly')
        self.group_box.grid(row=0, column=1, sticky='ew', padx=6)
        self.group_box.bind('<<ComboboxSelected>>', lambda e: self.show_group())
        bf = ttk.Frame(f)
        bf.grid(row=0, column=2, columnspan=2, sticky='e')
        ttk.Button(bf, text='+ New', command=self.new_dialog).pack(side='left')
        ttk.Button(bf, text='Manage…', command=self.manage_dialog).pack(side='left', padx=(6, 0))
        ttk.Button(bf, text='⚙', width=3, command=self.settings_dialog).pack(side='left', padx=(6, 0))

        # co-op only (coop_installed): the character, shown with its picture
        self.char_lbl = ttk.Label(f, text='Character')
        self.char_lbl.grid(row=1, column=0, sticky='w', pady=(10, 0))
        self.char_var = tk.StringVar()
        self.char_box = ttk.Combobox(f, textvariable=self.char_var, state='readonly',
                                     values=[l for _, l in coop.CHARACTERS] if coop else [])
        self.char_box.grid(row=1, column=1, sticky='w', padx=6, pady=(10, 0))
        self.char_box.bind('<<ComboboxSelected>>', lambda e: (self.set_group_field('character', coop.CHAR_ID[self.char_var.get()]),
                                                              self.show_picture()))
        bg = ttk.Style(root).lookup('TFrame', 'background') or root.cget('background')
        self.pic = tk.Canvas(f, width=PIC_W, height=PIC_H, highlightthickness=0, background=bg)
        self.pic.grid(row=1, column=3, rowspan=2, sticky='ne', padx=(10, 0), pady=(10, 0))
        self.pic_files, self.pic_images = {}, {}

        ttk.Label(f, text='Save').grid(row=2, column=0, sticky='nw', pady=(10, 0))
        self.save_lbl = ttk.Label(f, text='', justify='left')
        self.save_lbl.grid(row=2, column=1, columnspan=2, sticky='nw', padx=6, pady=(10, 0))

        mf = ttk.LabelFrame(f, text='Mode', padding=10)
        mf.grid(row=3, column=0, columnspan=4, sticky='ew', pady=(14, 0))
        mf.columnconfigure(1, weight=1)
        self.mode = tk.StringVar(value='solo')
        self.host_rb = ttk.Radiobutton(mf, text='Host', value='host', variable=self.mode, command=self.mode_changed)
        self.host_rb.grid(row=0, column=0, sticky='w')
        self.addr_frame = ttk.Frame(mf)
        self.addr_frame.grid(row=0, column=1, sticky='w', padx=8)
        self.join_rb = ttk.Radiobutton(mf, text='Join', value='join', variable=self.mode, command=self.mode_changed)
        self.join_rb.grid(row=1, column=0, sticky='w', pady=(8, 0))
        self.join_frame = jf = ttk.Frame(mf)
        jf.grid(row=1, column=1, sticky='w', padx=8, pady=(8, 0))
        self.peer_var = tk.StringVar()
        self.peer_box = ttk.Combobox(jf, textvariable=self.peer_var, width=24)
        self.peer_box.pack(side='left')
        self.port_lbl = ttk.Label(jf, text='')
        self.port_lbl.pack(side='left', padx=(6, 0))
        self.solo_rb = ttk.Radiobutton(mf, text=SOLO_LABEL, value='solo', variable=self.mode, command=self.mode_changed)
        self.solo_rb.grid(row=2, column=0, columnspan=2, sticky='w', pady=(8, 0))

        # TASK-153: per profile, only when the install has VR (no tick box at all otherwise); checked again at every start
        self.vr_ok = False
        self.vr_var = tk.BooleanVar()
        self.vr_box = ttk.Checkbutton(f, text=VR_LABEL, variable=self.vr_var, command=self.vr_changed)
        self.vr_box.grid(row=4, column=0, columnspan=4, sticky='w', pady=(12, 0))
        # VR foveation, per profile: shown while Launch in VR is ticked; the strength only when foveation is on
        self.fov_frame = ttk.Frame(f)
        self.fov_frame.grid(row=5, column=0, columnspan=4, sticky='w', padx=(24, 0), pady=(6, 0))
        ttk.Label(self.fov_frame, text=FOV_LABEL).pack(side='left')
        self.fov_var, self.fov_st_var = tk.StringVar(), tk.StringVar()
        self.fov_box = ttk.Combobox(self.fov_frame, textvariable=self.fov_var, state='readonly', width=18,
                                    values=[t for _, t in FOV_MODES])
        self.fov_box.pack(side='left', padx=(8, 0))
        self.fov_box.bind('<<ComboboxSelected>>', lambda e: self.fov_changed())
        self.fov_st_box = ttk.Combobox(self.fov_frame, textvariable=self.fov_st_var, state='readonly', width=10,
                                       values=[t for _, t in FOV_STRENGTHS])
        self.fov_st_box.pack(side='left', padx=(8, 0))
        self.fov_st_box.bind('<<ComboboxSelected>>', lambda e: self.fov_changed())

        pf = ttk.Frame(f)
        pf.grid(row=6, column=0, columnspan=4, sticky='ew', pady=(10, 0))
        self.status = ttk.Label(pf, text='')
        self.status.pack(side='left')
        self.stop_btn = ttk.Button(pf, text='Stop', command=self.stop, state='disabled')
        self.stop_btn.pack(side='right')
        self.play_btn = ttk.Button(pf, text='Play', command=self.play, style='Accent.TButton', width=18)
        self.play_btn.pack(side='right', padx=(0, 6))

        lf = ttk.Frame(f)
        lf.grid(row=7, column=0, columnspan=4, sticky='nsew', pady=(10, 0))
        f.rowconfigure(7, weight=1)
        self.log = tk.Text(lf, height=12, wrap='word', state='disabled', font=('monospace', 9), relief='flat')
        sb = ttk.Scrollbar(lf, command=self.log.yview)
        self.log.configure(yscrollcommand=sb.set)
        sb.pack(side='right', fill='y')
        self.log.pack(side='left', fill='both', expand=True)

        root.protocol('WM_DELETE_WINDOW', self.close)
        self.refresh_install()
        self.refresh_groups(self.c.get('last'))
        self.load_pictures()
        root.after(100, self.pump)

    # -- what the install offers
    def refresh_install(self):
        """Show the controls the install offers (start, a changed install folder, each Play): Host/Join, character and
        picture only with co-op; the Launch in VR tick box only with VR."""
        self.coop_ok = coop_installed(self.c.get('install'))
        self.vr_ok = vr_installed(self.c.get('install'))
        for w in (self.host_rb, self.addr_frame, self.join_rb, self.join_frame, self.char_lbl, self.char_box, self.pic):
            w.grid() if self.coop_ok else w.grid_remove()
        self.vr_box.grid() if self.vr_ok else self.vr_box.grid_remove()
        self.show_fov()

    def show_fov(self):
        """The foveation controls: with VR installed and ticked; the strength only when foveation is on."""
        g = self.group()
        on = bool(self.vr_ok and g and g.get('vr'))
        self.fov_frame.grid() if on else self.fov_frame.grid_remove()
        m = (g or {}).get('foveation') if (g or {}).get('foveation') in dict(FOV_MODES) else 'off'
        st = (g or {}).get('foveation_strength') if (g or {}).get('foveation_strength') in dict(FOV_STRENGTHS) else 'balanced'
        self.fov_var.set(dict(FOV_MODES)[m])
        self.fov_st_var.set(dict(FOV_STRENGTHS)[st])
        self.fov_st_box.pack(side='left', padx=(8, 0)) if m != 'off' else self.fov_st_box.pack_forget()

    def vr_changed(self):
        self.set_group_field('vr', bool(self.vr_var.get()))
        self.show_fov()

    def fov_changed(self):
        m = next(k for k, t in FOV_MODES if t == self.fov_var.get())
        st = next(k for k, t in FOV_STRENGTHS if t == self.fov_st_var.get())
        g = self.group()
        if g:
            g['foveation'], g['foveation_strength'] = m, st
            save_conf(self.c)
        self.show_fov()

    def controls(self):
        """The optional controls on show (--selftest prints them; tests check them)."""
        return ['solo'] + (['host', 'join', 'character'] if self.coop_ok else []) + (['vr'] if self.vr_ok else [])

    # -- profiles
    def group(self):
        name = self.group_var.get()
        return next((g for g in self.c['groups'] if g['name'] == name), None)

    def refresh_groups(self, select_id=None):
        names = [g['name'] for g in self.c['groups']]
        self.group_box['values'] = names
        g = next((g for g in self.c['groups'] if g['id'] == select_id), None) or (self.c['groups'][0] if names else None)
        self.group_var.set(g['name'] if g else '')
        self.show_group()

    def set_group_field(self, k, v):
        g = self.group()
        if g:
            g[k] = v
            save_conf(self.c)

    def show_group(self):
        g = self.group()
        has = g is not None
        self.play_btn.configure(state='normal' if has and not self.proc else 'disabled')
        if not has:
            self.save_lbl.configure(text='No profile yet: press + New to make one.')
            self.char_var.set('')
            return
        self.c['last'] = g['id']
        save_conf(self.c)
        if coop:
            self.char_var.set(coop.CHAR_LABEL.get(g.get('character', ''), g.get('character', '')))
        self.vr_var.set(bool(g.get('vr')))
        self.show_fov()
        self.show_picture()
        self.mode.set(mode_of(g, self.c.get('install')))
        self.peer_box['values'] = g.get('recent', [])
        self.peer_var.set(g.get('peer', ''))
        self.mode_changed(save=False)

    def show_save(self):
        g = self.group()
        if not g:
            return
        s = slots(g['profile'])
        solo = self.mode.get() == 'solo'
        if s:
            when = time.strftime('%Y-%m-%d %H:%M', time.localtime(s[0][0]))
            txt = f'{s[0][1]} · saved {when} · {len(s)} slot{"s" * (len(s) != 1)}'
        elif solo:
            txt = "No save yet: Play starts the game's own new game (with the prologue)."
        else:
            txt = 'No save yet: Play starts a new co-op game after the prologue (choose Continue at the title).'
        b = len(backups(g['profile'], player_name(self.c)))
        if self.coop_ok and not solo:
            txt += f'\n{beaten_count(g["profile"])} enemies beaten until the next Blood Moon · {b} backups of your save'
        else:
            txt += f'\n{b} backups of your save'
        self.save_lbl.configure(text=txt)

    # -- character pictures (co-op: char_pictures.py, the game's character directory art, from the install's romfs)
    def load_pictures(self):
        """The cached pictures now; the missing ones extracted in a thread (about 2 s, once per game dump)."""
        if not (coop and self.coop_ok):
            return
        cp = coop.char_pictures
        romfs = Path(self.c.get('install') or '.') / 'romfs'
        have = {ch: cp.cached(romfs, ch, PIC_H) for ch in cp.PICTURES}
        if all(have.values()):
            self.pic_files = have
            self.show_picture()
            return

        def work():
            try:
                files = cp.extract_all(romfs, PIC_H, log=lambda s: None)
                self.lines.put(('pictures', files, None))
            except Exception as e:   # no astcenc, no install yet, an unexpected texture: name cards then
                self.lines.put(('pictures', {}, str(e)))
        threading.Thread(target=work, daemon=True).start()

    def show_picture(self):
        cv = self.pic
        cv.delete('all')
        if not (coop and self.coop_ok):
            return
        g = self.group()
        ch = g.get('character', '') if g else ''
        f = self.pic_files.get(ch)
        if f:
            if ch not in self.pic_images:
                try:
                    self.pic_images[ch] = tk.PhotoImage(file=str(f))
                except tk.TclError:
                    self.pic_images[ch] = None
            img = self.pic_images[ch]
            if img:
                cv.create_image(PIC_W // 2, PIC_H, image=img, anchor='s')
                return
        if not g:
            return
        # a name card: the game has no picture of this one (Link, Yona, Zelda's dress), or the extraction failed
        fg = ttk.Style(self.root).lookup('TLabel', 'foreground') or 'white'
        cv.create_rectangle(8, 20, PIC_W - 8, PIC_H - 4, outline='#5a5a5a', width=2, dash=(4, 3))
        name = coop.CHAR_LABEL.get(ch, ch) if ch else 'F1 setting'
        cv.create_text(PIC_W // 2, PIC_H // 2 + 8, text=name, fill=fg, width=PIC_W - 24, justify='center',
                       font=('TkDefaultFont', 12, 'bold'))

    def mode_changed(self, save=True):
        if save:
            self.set_group_field('mode', self.mode.get())
        m = self.mode.get()
        self.show_save()
        if not self.coop_ok:
            return
        # Solo runs the game as without co-op: no co-op character there (the game's F1 row decides)
        self.char_box.configure(state='disabled' if m == 'solo' else 'readonly')
        self.peer_box.configure(state='normal' if m == 'join' else 'disabled')
        self.port_lbl.configure(text=f'port {self.c["port"]}')
        for w in self.addr_frame.winfo_children():
            w.destroy()
        if m == 'host':
            addrs = coop.local_addresses()
            if not addrs:
                ttk.Label(self.addr_frame, text='no network address found').pack(anchor='w')
            for a, kind in addrs[:3]:
                row = ttk.Frame(self.addr_frame)
                row.pack(anchor='w')
                ttk.Label(row, text=f'{a}  ({kind})', width=28).pack(side='left')
                ttk.Button(row, text='Copy', command=lambda a=a: self.copy(a)).pack(side='left')
        elif m == 'join':
            ttk.Label(self.addr_frame, text="the host's address, or a co-op server's (totk-coop-server)").pack(anchor='w')

    def copy(self, text):
        self.root.clipboard_clear()
        self.root.clipboard_append(text)
        self.status.configure(text=f'{text} copied')

    # -- play
    def check_ready(self, mode):
        c = self.c
        exe = 'totk.exe' if WIN else 'totk'
        if not c.get('install') or not (Path(c['install']) / exe).is_file():
            messagebox.showerror(TITLE, f'Choose your TotK Recomp install folder first (⚙ settings): the folder with {exe} and romfs.')
            return False
        if mode != 'solo' and not (c.get('player') or '').strip():
            messagebox.showerror(TITLE, 'Give your player name first (⚙ settings).')
            return False
        return True

    def play(self):
        g = self.group()
        self.refresh_install()   # co-op or VR removed meanwhile: Solo / a flat start then
        m = mode_of(g, self.c.get('install')) if g else 'solo'
        if g and self.mode.get() != m:   # shown as Solo; the profile keeps its own mode for when co-op is back
            self.mode.set(m)
            self.mode_changed(save=False)
        if not g or self.proc or not self.check_ready(m):
            return
        peer = self.peer_var.get().strip()
        if m == 'join':
            if not peer:
                messagebox.showerror(TITLE, "Type the host's or the co-op server's address to join.")
                return
            g['peer'] = peer
            g['recent'] = [peer] + [p for p in g.get('recent', []) if p != peer][:7]
            self.peer_box['values'] = g['recent']
            save_conf(self.c)
        if m != 'solo' and slots(g['profile']) and not coop.is_coop_profile(g['profile']):
            messagebox.showerror(TITLE, f'"{g["name"]}" holds a save started without co-op (no coop-profile.txt): co-op plays only '
                                        'co-op profiles. Play it Solo, or make a new profile (+ New) for co-op.')
            return
        if not slots(g['profile']) and not messagebox.askokcancel(
                TITLE, f'"{g["name"]}" has no save yet: ' + (
                    "start the game's own new game for it (with the prologue)?" if m == 'solo' else
                    'start a new co-op game for it (after the prologue, choose Continue at the title)?')):
            return
        cmd = command(self.c, g, m, peer, self.vr_ok)
        self.write(f'$ {shlex.join(cmd)}\n')
        if self.dry_run:
            return
        kw = {'start_new_session': True} if os.name == 'posix' else {'creationflags': subprocess.CREATE_NO_WINDOW}
        self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                     stdin=subprocess.PIPE if WIN else subprocess.DEVNULL,
                                     env=session_env(self.c, m, g, self.vr_ok), text=True, errors='replace', bufsize=1, **kw)
        threading.Thread(target=self.reader, args=(self.proc,), daemon=True).start()
        vr = ' in VR' if self.vr_ok and g.get('vr') else ''
        if m == 'solo':
            self.status.configure(text=f'Playing solo{vr}…')
        else:
            who = coop.CHAR_LABEL.get(g.get('character'), 'your F1 character')
            self.status.configure(text=('Hosting' if m == 'host' else f'Joining {peer}') + f' as {who}{vr}…')
        self.play_btn.configure(state='disabled')
        self.stop_btn.configure(state='normal')
        self.group_box.configure(state='disabled')

    def reader(self, p):
        for line in p.stdout:
            self.lines.put(line)
        p.wait()
        self.lines.put(None)

    def pump(self):
        try:
            while True:
                line = self.lines.get_nowait()
                if isinstance(line, tuple) and line[0] == 'pictures':
                    self.pic_files, self.pic_images = line[1], {}
                    if line[2]:
                        self.write(f'(character pictures: {line[2]}; name cards instead)\n')
                    self.show_picture()
                    continue
                if line is None:
                    rc = self.proc.returncode if self.proc else '?'
                    self.proc = None
                    self.write(f'--- session ended (exit {rc})\n')
                    self.status.configure(text='Session ended' + ('' if rc == 0 else f' (exit {rc}: see the log)'))
                    self.stop_btn.configure(state='disabled')
                    self.group_box.configure(state='readonly')
                    self.show_group()   # the save line is new now
                else:
                    self.write(line)
        except queue.Empty:
            pass
        self.root.after(100, self.pump)

    def write(self, text):
        self.log.configure(state='normal')
        self.log.insert('end', text)
        n = int(self.log.index('end-1c').split('.')[0])
        if n > LOG_LINES:
            self.log.delete('1.0', f'{n - LOG_LINES}.0')
        self.log.see('end')
        self.log.configure(state='disabled')

    def stop(self):
        """Ctrl+C to coop_play.py / solo_play.py: it closes the game and still backs the save up (co-op: coop_session.py's
        `end`, with the beaten list)."""
        if self.proc and self.proc.poll() is None:
            self.status.configure(text='Stopping: the game closes, then the save is backed up…')
            if WIN:   # --stop-on-stdin
                try:
                    self.proc.stdin.write('stop\n')
                    self.proc.stdin.flush()
                except OSError:
                    pass
            else:
                self.proc.send_signal(signal.SIGINT)

    def close(self):
        if self.proc and self.proc.poll() is None:
            if not messagebox.askyesno(TITLE, 'A game is running. Stop it and close?'):
                return
            self.stop()
            try:
                self.proc.wait(60)
            except subprocess.TimeoutExpired:
                pass
        self.root.destroy()

    # -- dialogs
    def new_dialog(self):
        d = tk.Toplevel(self.root)
        d.title('New profile')
        d.transient(self.root)
        f = ttk.Frame(d, padding=14)
        f.pack(fill='both', expand=True)
        ttk.Label(f, text='Name (e.g. "Main", "Josh", "Dani & Rui")').grid(row=0, column=0, columnspan=2, sticky='w')
        name = tk.StringVar()
        e = ttk.Entry(f, textvariable=name, width=36)
        e.grid(row=1, column=0, columnspan=2, sticky='ew', pady=(2, 10))
        ch = tk.StringVar(value=coop.CHAR_LABEL['link'] if coop else '')
        if self.coop_ok:
            ttk.Label(f, text='Character').grid(row=2, column=0, sticky='w')
            ttk.Combobox(f, textvariable=ch, state='readonly', values=[l for _, l in coop.CHARACTERS]).grid(row=2, column=1, sticky='w')
        ttk.Label(f, text='Its folder starts empty: the first Play starts a new game for it.', foreground='#8a8a8a').grid(
            row=7, column=0, columnspan=2, sticky='w', pady=(12, 0))

        def ok():
            n = name.get().strip()
            if not n or any(g['name'] == n for g in self.c['groups']):
                messagebox.showerror('New profile', 'Give the profile a name not used yet.', parent=d)
                return
            g = new_group(self.c, n, coop.CHAR_ID[ch.get()] if self.coop_ok else '',
                          'host' if self.coop_ok else 'solo')
            save_conf(self.c)
            d.destroy()
            self.refresh_groups(g['id'])
        bf = ttk.Frame(f)
        bf.grid(row=8, column=0, columnspan=2, sticky='e', pady=(14, 0))
        ttk.Button(bf, text='Cancel', command=d.destroy).pack(side='right')
        ttk.Button(bf, text='Create', style='Accent.TButton', command=ok).pack(side='right', padx=(0, 6))
        e.focus_set()
        d.bind('<Return>', lambda ev: ok())

    def manage_dialog(self):
        d = tk.Toplevel(self.root)
        d.title('Manage profiles')
        d.transient(self.root)
        f = ttk.Frame(d, padding=14)
        f.pack(fill='both', expand=True)
        lb = tk.Listbox(f, height=10, width=34, activestyle='none', relief='flat')
        lb.grid(row=0, column=0, rowspan=8, sticky='nsew')
        info = ttk.Label(f, text='', justify='left', wraplength=360)
        info.grid(row=8, column=0, columnspan=2, sticky='w', pady=(10, 0))

        def fill(sel=None):
            lb.delete(0, 'end')
            for g in self.c['groups']:
                lb.insert('end', g['name'])
            if self.c['groups']:
                i = next((i for i, g in enumerate(self.c['groups']) if g['id'] == sel), 0)
                lb.selection_set(i)
            show()

        def cur():
            s = lb.curselection()
            return self.c['groups'][s[0]] if s else None

        def show(_e=None):
            g = cur()
            if not g:
                info.configure(text='')
                return
            s = slots(g['profile'])
            info.configure(text=f"Folder: {g['profile']}{'' if owned(g, 'profile') else '  (imported: left in place)'}\n"
                                f"Slots: {', '.join(n for _, n in s) or 'none yet'}")
        lb.bind('<<ListboxSelect>>', show)

        def rename():
            g = cur()
            if not g:
                return
            n = simpledialog.askstring('Rename', 'New name:', initialvalue=g['name'], parent=d)
            if n and n.strip() and not any(x['name'] == n.strip() for x in self.c['groups']):
                g['name'] = n.strip()
                save_conf(self.c)
                fill(g['id'])

        def duplicate():
            g = cur()
            if not g:
                return
            n = simpledialog.askstring('Duplicate', 'Name of the copy:', initialvalue=g['name'] + ' (copy)', parent=d)
            if n and n.strip() and not any(x['name'] == n.strip() for x in self.c['groups']):
                ng = duplicate_group(self.c, g, n.strip())
                save_conf(self.c)
                fill(ng['id'])

        def import_profile():
            p = filedialog.askdirectory(parent=d, title='A game profile folder (with account.uid and save/)')
            if not p:
                return
            if not ((Path(p) / 'coop-profile.txt').is_file() or (Path(p) / 'account.uid').is_file()):
                messagebox.showerror('Import', 'That folder is not a game profile (no account.uid, no coop-profile.txt).', parent=d)
                return
            n = simpledialog.askstring('Import', 'Profile name:', initialvalue=Path(p).name, parent=d)
            if not n or any(x['name'] == n for x in self.c['groups']):
                return
            co = self.coop_ok and (Path(p) / 'coop-profile.txt').is_file()
            g = {'id': slug(n, {x['id'] for x in self.c['groups']}), 'name': n, 'profile': p,
                 'character': '', 'mode': 'join' if co else 'solo', 'peer': '', 'recent': []}
            self.c['groups'].append(g)
            save_conf(self.c)
            fill(g['id'])

        def delete():
            g = cur()
            if not g:
                return
            what = ('Its folders move to ' + str(DATA / 'trash') + '.') if owned(g, 'profile') else \
                'It was imported: only the launcher forgets it, its folders stay where they are.'
            if messagebox.askyesno('Delete profile', f'Delete "{g["name"]}"? {what}', parent=d):
                delete_group(self.c, g)
                save_conf(self.c)
                fill()

        def open_folder(key):
            g = cur()
            if g:
                if WIN:
                    os.startfile(g[key])
                else:
                    subprocess.Popen(['xdg-open', g[key]])

        for i, (t, fn) in enumerate([('Rename…', rename), ('Duplicate…', duplicate), ('Import profile…', import_profile),
                                     ('Delete…', delete), ('Open folder', lambda: open_folder('profile'))]):
            ttk.Button(f, text=t, command=fn, width=16).grid(row=i, column=1, sticky='ew', padx=(10, 0), pady=2)
        ttk.Button(f, text='Close', command=d.destroy).grid(row=9, column=1, sticky='e', pady=(12, 0))
        d.protocol('WM_DELETE_WINDOW', d.destroy)
        d.bind('<Destroy>', lambda e: e.widget is d and self.refresh_groups(self.c.get('last')))
        fill(self.c.get('last'))

    def settings_dialog(self):
        d = tk.Toplevel(self.root)
        d.title('Settings')
        d.transient(self.root)
        f = ttk.Frame(d, padding=14)
        f.pack(fill='both', expand=True)
        f.columnconfigure(1, weight=1)
        vars_ = {}
        rows = [('player', 'Player name'), ('install', 'TotK Recomp install folder'), ('port', 'Co-op port'),
                ('env', 'Extra environment (A=b C=d)'), ('game_args', 'Extra game arguments')]
        for i, (k, label) in enumerate(rows):
            ttk.Label(f, text=label).grid(row=i, column=0, sticky='w', pady=3)
            vars_[k] = tk.StringVar(value=str(self.c.get(k, '')))
            ttk.Entry(f, textvariable=vars_[k], width=46).grid(row=i, column=1, sticky='ew', padx=6, pady=3)
        ttk.Button(f, text='…', width=3, command=lambda: vars_['install'].set(
            filedialog.askdirectory(parent=d, initialdir=vars_['install'].get() or str(Path.home())) or vars_['install'].get())
        ).grid(row=1, column=2)

        def ok():
            for k, v in vars_.items():
                self.c[k] = v.get().strip()
            save_conf(self.c)
            d.destroy()
            self.refresh_install()   # another install may have co-op or VR, or not
            self.show_group()
            self.load_pictures()   # another install may be another game dump
        bf = ttk.Frame(f)
        bf.grid(row=len(rows), column=0, columnspan=3, sticky='e', pady=(12, 0))
        ttk.Button(bf, text='Cancel', command=d.destroy).pack(side='right')
        ttk.Button(bf, text='Save', style='Accent.TButton', command=ok).pack(side='right', padx=(0, 6))


def main(argv=None):
    a = sys.argv[1:] if argv is None else list(argv)
    if '-h' in a or '--help' in a:
        print(__doc__)
        return 0
    global CONF
    if '--config' in a:
        CONF = Path(a[a.index('--config') + 1]).expanduser().resolve()
    conf = first_run(load_json(CONF))
    save_conf(conf)
    root = tk.Tk()
    app = Launcher(root, conf, dry_run='--dry-run' in a or '--selftest' in a)
    if '--selftest' in a:
        print('controls: ' + ' '.join(app.controls()))
        g = app.group()
        if g:
            m = mode_of(g, conf.get('install'))
            print(shlex.join(command(conf, g, m, g.get('peer') or '127.0.0.1', app.vr_ok)))
        root.after(800, root.destroy)
    root.mainloop()
    return 0


if __name__ == '__main__':
    sys.exit(main())
