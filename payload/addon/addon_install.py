#!/usr/bin/env python3
"""The add-on installer for TotK Recomp Multiplayer (module coop) and VR for TotK Recomp (module vr) (TASK-150, TASK-151).
Adds its module to the player's own TotK Recomp install, in place, or takes it out again. Either add-on can be installed
alone, or both one after the other in any order (Saito, 2026-12-03). Run with the upstream setup's own Python (the add-on's
starters do that).

    addon_install.py --upstream SETUP [--install FOLDER] [--remove] [--cli]

  --upstream  the official TotK Recomp setup folder, the pinned release only (ADDON.json "upstream"): Windows the unzipped
              TotK-Setup-<v>-windows folder, Linux the AppImage unpacked with --appimage-extract (install.sh does that)
  --install   the player's TotK Recomp install made with that setup (default: the one upstream's setup remembers)
  --remove    take this add-on's module out of the install again (the others stay; with none left the install is plain
              TotK Recomp again)
  --cli       no window: print the steps and the installer's events

Every line goes to <add-on>/addon-install.log as well (written anew each run).

What it does, in order:
  1. checks the upstream setup's VERSION against the pinned one (anything else is refused, with the release's link) and that
     the install is a finished TotK Recomp install;
  2. keeps this add-on's payload in <install>/addons/<module>/ and records the module in <install>/addons/modules.json, so
     a later rebuild (the other add-on, a removal) has every installed module's files even when an add-on folder is gone;
  3. the setup for this install, <install>/addons/setup: a copy of the upstream setup, the newest core of the installed
     add-ons laid over it (ADDON.json "core"; both add-ons carry it), then each installed module's files
     (tools/coop/addon/modules.py), the Linux build headers the TotK Recomp setup lacks, upstream's prebuilt runtime libraries
     taken out, and the patch sets and settings blocks of the modules not installed removed. A server's world in it
     (server/world, server/server.json) survives;
  4. that setup's installer (upstream's own installer with the add-ons' changes) on the install: python -m installer --dest
     <install> --root <setup> [--vr]. Its extract step counts as done (the game files are already there: no keys, no game
     files are read), it lifts again when the patch sets changed, compiles the whole runtime with the installed modules on
     this PC (no library ships: Saito, 2026-12-03) and builds what the modules need (co-op: the other players' figures,
     horses, characters; VR: its shortcut and, on Windows, the OpenXR loader). Its recent-folder file is the add-ons' own;
  5. co-op: the launcher's install folder set to the install, on Linux app-menu entries; <add-on>/install.txt names the install
     for the add-on's starters.

Nothing here reads prod.keys or opens an NSP, XCI or NCA: the add-ons start from what upstream's setup already produced.
Running TotK Recomp's own setup on the install again builds plain TotK Recomp; run the add-on installers again after it.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import threading
from pathlib import Path

WIN = os.name == 'nt'
HERE = Path(__file__).resolve().parent            # <add-on>/payload/addon (in a release) or tools/coop/addon (source)
ADDON = HERE.parent.parent                        # the add-on folder
PAYLOAD = HERE.parent
sys.path.insert(0, str(HERE))
import modules  # noqa: E402  (tools/coop/addon/modules.py, shipped beside this file)

STATE_NAME = 'totk-install.json'                  # installer/state.py NAME
STORE = 'addons'                                  # <install>/addons: modules.json, <module>/ payload copies, setup/
KEEP_IN_SETUP = ('server/world', 'server/server.json')   # a server app run from the setup keeps its world there
PROGRAMS = ('bin/astcenc', 'server/totk-coop-server', 'bin/totk-coop-server', 'totk-recomp-launcher', 'totk-coop-launcher',
            'totk-coop', 'totk-coop-server-view', 'server/totk-coop-server-app')


class AddonError(Exception):
    pass


def addon_info(payload=PAYLOAD):
    """payload/ADDON.json: {"name", "module", "version", "core", "commit", "os", "upstream": {"version", "url"}}"""
    try:
        info = json.loads((Path(payload) / 'ADDON.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        raise AddonError(f'{Path(payload) / "ADDON.json"} is missing or broken: unpack the add-on again') from None
    if info.get('module') not in modules.MODULES:
        raise AddonError(f'{Path(payload) / "ADDON.json"} names no known module: unpack the add-on again')
    return info


INFO = None
TITLE = 'TotK Recomp add-on'


def setup_python(setup, gui=False):
    setup = Path(setup)
    if WIN:
        return setup / 'python' / ('pythonw.exe' if gui else 'python.exe')
    return setup / 'python' / 'bin' / 'python3'


# ---- 1. the upstream setup and the install

def check_upstream(setup, info):
    setup = Path(setup)
    want, url = info['upstream']['version'], info['upstream']['url']
    vf = setup / 'VERSION'
    if not vf.is_file() or not (setup / 'installer').is_dir() or not setup_python(setup).is_file():
        raise AddonError(f'{setup} is not a TotK Recomp setup folder (no VERSION, installer/ or python/).\n'
                         f'This add-on needs TotK Recomp {want.split("+")[0]}: {url}')
    have = vf.read_text(encoding='utf-8').strip()
    if have != want:
        raise AddonError(f'{setup} is TotK Recomp {have}; this add-on is made for {want} only.\n'
                         f'Get that release ({url}), or the add-on version made for yours.')
    return have


def recent_install():
    """The install folder upstream's setup remembers (installer/recent.py), or None."""
    if WIN:
        p = Path(os.environ.get('LOCALAPPDATA') or Path.home()) / 'TotK Recomp' / 'setup.json'
    else:
        p = Path(os.environ.get('XDG_STATE_HOME') or Path.home() / '.local' / 'state') / 'totk-recomp' / 'setup.json'
    try:
        d = json.loads(p.read_text(encoding='utf-8')).get('dest')
        return Path(d) if d else None
    except (OSError, ValueError, AttributeError):
        return None


def check_install(inst):
    inst = Path(inst)
    missing = [n for n in (STATE_NAME, 'romfs/romfs.bin', 'romfs/index.json', 'exefs') if not (inst / n).exists()]
    if missing:
        raise AddonError(f'{inst} is not a finished TotK Recomp install (missing: {", ".join(missing)}).\n'
                         'Install the game with the TotK Recomp setup first, then run this add-on.')
    try:
        st = json.loads((inst / STATE_NAME).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        raise AddonError(f'{inst / STATE_NAME} is unreadable') from None
    if 'extract' not in st.get('steps', {}):
        raise AddonError(f'{inst}: its game files were never extracted to the end; finish the TotK Recomp install first.')
    return st


# ---- 2. the store in the install

def read_modules(inst):
    try:
        d = json.loads((Path(inst) / STORE / 'modules.json').read_text(encoding='utf-8'))
        return d if isinstance(d.get('modules'), dict) else {'modules': {}}
    except (OSError, ValueError):
        return {'modules': {}}


def write_modules(inst, d):
    p = Path(inst) / STORE / 'modules.json'
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_name(p.name + '.tmp')
    tmp.write_text(json.dumps(d, indent=1) + '\n', encoding='utf-8')
    os.replace(tmp, p)


def store_payload(inst, info, log):
    """<install>/addons/<module>: this add-on's payload (ADDON.json, core/, module/, build-deps/, remove.txt)."""
    dst = Path(inst) / STORE / info['module']
    tmp = dst.with_name(dst.name + '.new')
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    for name in ('ADDON.json', 'remove.txt', 'core', 'module', 'build-deps'):
        src = PAYLOAD / name
        if src.is_dir():
            shutil.copytree(src, tmp / name)
        elif src.is_file():
            shutil.copy2(src, tmp / name)
    if dst.exists():
        shutil.rmtree(dst)
    tmp.replace(dst)
    log(f'kept {info["name"]} {info["version"]} in {dst}')


# ---- 3. the setup

def lay_over(src, out):
    n = 0
    for p in sorted(Path(src).rglob('*')):
        rel = p.relative_to(src)
        d = out / rel
        if p.is_dir():
            d.mkdir(parents=True, exist_ok=True)
            continue
        d.parent.mkdir(parents=True, exist_ok=True)
        if d.exists() or d.is_symlink():
            d.unlink()
        shutil.copy2(p, d)
        n += 1
    return n


def build_setup(upstream, inst, installed, log):
    """<install>/addons/setup from the upstream setup and the stored payloads of the modules in installed ({module: info})."""
    upstream, store = Path(upstream), Path(inst) / STORE
    out = store / 'setup'
    for m, info in installed.items():
        if info['upstream']['version'] != (upstream / 'VERSION').read_text(encoding='utf-8').strip():
            raise AddonError(f'{info["name"]} {info["version"]} is made for TotK Recomp {info["upstream"]["version"]}, '
                             f'not this setup: update that add-on too')
    core_from = max(installed, key=lambda m: (int(installed[m].get('core', 0)), m == INFO['module']))
    keep = {}
    for rel in KEEP_IN_SETUP:
        p = out / rel
        if p.exists():
            tmp = store / f'.keep-{p.name}'
            if tmp.exists():
                shutil.rmtree(tmp) if tmp.is_dir() else tmp.unlink()
            p.replace(tmp)
            keep[rel] = tmp
    if out.exists():
        shutil.rmtree(out)
    log(f'copying the TotK Recomp setup {upstream} -> {out}')
    shutil.copytree(upstream, out, symlinks=True, ignore=shutil.ignore_patterns('__pycache__'))
    n = lay_over(store / core_from / 'core', out)
    removed = 0
    rm = store / core_from / 'remove.txt'
    if rm.is_file():
        for line in rm.read_text(encoding='utf-8').splitlines():
            line = line.strip()
            if line and not line.startswith('#') and '..' not in line:
                p = out / line
                if p.is_dir():
                    shutil.rmtree(p)
                    removed += 1
                elif p.exists():
                    p.unlink()
                    removed += 1
    log(f'core {installed[core_from].get("core")} (from {installed[core_from]["name"]} {installed[core_from]["version"]}): '
        f'{n} files, {removed} of the setup removed')
    for m in modules.ORDER:
        if m in installed:
            k = lay_over(store / m / 'module', out)
            log(f'module {m}: {installed[m]["name"]} {installed[m]["version"]}, {k} files')
    for m in installed:   # the Linux headers the setup lacks for compiling the runtime (the same in every add-on)
        if (store / m / 'build-deps').is_dir():
            lay_over(store / m / 'build-deps', out)
    for lib in ('libtotkrt.a', 'libtotkrt-v2.a'):   # the setup's compile step then compiles the runtime from its sources
        (out / 'runtime' / lib).unlink(missing_ok=True)
    for rel, tmp in keep.items():
        (out / rel).parent.mkdir(parents=True, exist_ok=True)
        tmp.replace(out / rel)
    if not WIN:
        for rel in PROGRAMS:
            p = out / rel
            if p.is_file():
                p.chmod(0o755)
    base = (upstream / 'VERSION').read_text(encoding='utf-8').strip()
    (out / 'VERSION').write_text(base + ''.join(f'+{m}.{installed[m]["version"]}' for m in modules.ORDER if m in installed)
                                 + '\n', encoding='utf-8')
    # the marker installer/recent.py looks for: this setup's installs use <install>/addons/addon-recent.json, never upstream's
    (out / 'ADDON-SETUP.json').write_text(json.dumps({'modules': sorted(installed)}) + '\n', encoding='utf-8')
    return out


# ---- 4. the setup's installer

def run_installer(setup, inst, vr, log, event=None, cancel=None):
    """Runs the setup's installer on the install; 0 on success. event(dict) gets each JSON event."""
    setup, inst = Path(setup), Path(inst)
    env = dict(os.environ, TOTK_SETUP_RECENT=str(inst / STORE / 'addon-recent.json'), PYTHONUNBUFFERED='1')
    cmd = [str(setup_python(setup)), '-m', 'installer', '--dest', str(inst), '--root', str(setup)] + (['--vr'] if vr else [])
    log('running: ' + ' '.join(cmd))
    kw = {'creationflags': subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW} if WIN else {'start_new_session': True}
    p = subprocess.Popen(cmd, cwd=setup, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                         text=True, encoding='utf-8', errors='replace', bufsize=1, **kw)
    if cancel is not None:
        cancel.append(p)
    for line in p.stdout:
        line = line.rstrip('\n')
        try:
            e = json.loads(line)
        except ValueError:
            log(line)
            continue
        if event:
            event(e)
        if e.get('type') in ('step', 'error', 'warning', 'end', 'start'):
            log(json.dumps(e, ensure_ascii=False))
    return p.wait()


# ---- 5. co-op: the launcher and shortcuts

def launcher_conf_path():
    if WIN:
        return Path(os.environ.get('APPDATA') or Path.home()) / 'totk-coop-launcher.json'
    return Path.home() / '.config' / 'totk-coop-launcher.json'


def _same(a, b):
    try:
        return os.path.samefile(a, b)
    except OSError:
        return False


def point_launcher(inst, log):
    p = launcher_conf_path()
    try:
        c = json.loads(p.read_text(encoding='utf-8'))
    except (OSError, ValueError):
        c = {}
    if c.get('install') and Path(c['install']).is_dir() and not _same(c['install'], inst):
        log(f'launcher: keeps its install folder {c["install"]} (change it in its settings to use {inst})')
        return
    c['install'] = str(inst)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(json.dumps(c, indent=1), encoding='utf-8')
    log(f'launcher: install folder set to {inst}')


APP_ENTRIES = (('totk-recomp-multiplayer', 'totk-recomp-multiplayer', 'TotK Recomp Multiplayer', 'Play TotK Recomp together'),
               ('totk-recomp-multiplayer-server', 'totk-recomp-multiplayer-server', 'TotK Recomp Multiplayer Server',
                'Run a TotK Recomp Multiplayer server'))


def apps_dir():
    return Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share') / 'applications'


def desktop_entries(log):
    """Linux app-menu entries for the launcher and the server app (Windows: the starters in the add-on folder)."""
    if WIN:
        return
    apps = apps_dir()
    apps.mkdir(parents=True, exist_ok=True)
    for name, exe, title, comment in APP_ENTRIES:
        q = '"' + str(ADDON / exe).replace('\\', '\\\\').replace('"', '\\"').replace('$', '\\$').replace('`', '\\`') + '"'
        f = apps / f'{name}.desktop'
        f.write_text(f'[Desktop Entry]\nType=Application\nName={title}\nComment={comment}\nExec={q}\nIcon=applications-games\n'
                     'Terminal=false\nCategories=Game;\n', encoding='utf-8')
        f.chmod(0o755)
        log(f'app-menu entry: {f}')


def drop_desktop_entries(log):
    if WIN:
        return
    for name, *_ in APP_ENTRIES:
        f = apps_dir() / f'{name}.desktop'
        if f.is_file():
            f.unlink()
            log(f'app-menu entry removed: {f}')


# ---- all of it

def install(upstream, inst, log, event=None, cancel=None, remove=False):
    """All of it, every line also written to <add-on>/addon-install.log (new each run, for reports)."""
    with open(ADDON / 'addon-install.log', 'w', encoding='utf-8') as f:
        def tee(s):
            log(s)
            f.write(s + '\n')
            f.flush()
        try:
            (_remove if remove else _install)(upstream, inst, tee, event, cancel)
        except Exception as e:
            f.write(f'failed: {e}\n')
            raise


BUILD_DIR = Path('build-cache', 'work', 'build') if WIN else Path('.setup-temp', 'build')   # installer/layout.py TEMP_IN_DEST


def drop_leftovers(inst, log):
    """What the add-on steps made in the install, for the rebuild with upstream's own setup (it knows none of it): the co-op
    packs and characters (CharModels, CoopPeer), the VR shortcuts, icon and OpenXR loader (the VR step's record), and those
    steps' records in the install state."""
    p = inst / STATE_NAME
    st = json.loads(p.read_text(encoding='utf-8'))
    steps = st.get('steps', {})
    gone = [inst / 'mods' / 'CoopPeer', inst / 'profile' / 'characters']
    vr = steps.get('vr') or {}
    gone += [Path(x) for x in vr.get('shortcuts', [])]
    if vr.get('loader'):
        gone.append(inst / 'openxr_loader.dll')
    if vr.get('shortcuts') and not WIN:
        gone.append(inst / 'totk.ico')
    for g in gone:
        if g.is_dir():
            shutil.rmtree(g)
            log(f'removed {g}')
        elif g.exists():
            g.unlink()
            log(f'removed {g}')
    try:
        (inst / 'mods').rmdir()   # only when CoopPeer was all it held (the player's own mods stay)
    except OSError:
        pass
    for k in ('char_models', 'coop_peer', 'vr'):
        steps.pop(k, None)
    tmp = p.with_name(p.name + '.tmp')
    tmp.write_text(json.dumps(st, indent=1), encoding='utf-8')
    os.replace(tmp, p)


def _rebuild(upstream, inst, installed, log, event, cancel):
    inst = Path(inst)
    if installed:
        setup = build_setup(upstream, inst, installed, log)
    else:
        setup = Path(upstream)   # nothing left: upstream's own setup builds plain TotK Recomp again
        log('no add-on left: rebuilding plain TotK Recomp with its own setup')
        drop_leftovers(inst, log)
    # the build folder's objects are reused by file time, and the setups' files keep their packages' times: after a change of
    # modules a changed source could look older than its object and not be compiled again. A clean build folder makes every
    # rebuild compile from its own setup's files (a precaution; the matrix's binaries differ from the plain one only in the
    # setup path the game keeps for its own rebuild: TASK-151 test 269).
    if (inst / BUILD_DIR).is_dir():
        shutil.rmtree(inst / BUILD_DIR)
        log(f'build folder cleared ({BUILD_DIR.as_posix()}): the runtime and game code compile anew')
    rc = run_installer(setup, inst, 'vr' in installed, log, event, cancel)
    if rc:
        cores = {i.get('core') for i in installed.values()}
        hint = ('\nThe installed add-ons carry different cores: update the older add-on to its latest version.'
                if len(cores) > 1 else '')
        raise AddonError(f'the install failed (installer exit {rc}): see the lines above and {ADDON / "addon-install.log"}' + hint)
    if not installed:
        shutil.rmtree(inst / STORE, ignore_errors=True)


def installed_infos(inst):
    out = {}
    for m in read_modules(inst)['modules']:
        p = Path(inst) / STORE / m
        if (p / 'ADDON.json').is_file():
            out[m] = addon_info(p)
    return out


def _install(upstream, inst, log, event, cancel):
    info = INFO
    v = check_upstream(upstream, info)
    inst = Path(inst)
    log(f'{info["name"]} {info["version"]} on TotK Recomp {v}, into {inst}')
    check_install(inst)
    store_payload(inst, info, log)
    d = read_modules(inst)
    before = json.loads(json.dumps(d))
    d['modules'][info['module']] = {'version': info['version'], 'core': info.get('core'), 'commit': info.get('commit')}
    write_modules(inst, d)
    installed = installed_infos(inst)
    log('modules in this install: ' + ', '.join(f'{installed[m]["name"]} {installed[m]["version"]}' for m in installed))
    try:
        _rebuild(upstream, inst, installed, log, event, cancel)
    except BaseException:
        # the game in the install is still the one before this run: the list says so again (a new run retries)
        write_modules(inst, before)
        raise
    if info['module'] == 'coop':
        point_launcher(inst, log)
        desktop_entries(log)
    (ADDON / 'install.txt').write_text(str(inst) + '\n', encoding='utf-8')   # the starters' pointer to <install>/addons/setup
    (ADDON / 'addon-install.json').write_text(json.dumps({'upstream': str(upstream), 'install': str(inst),
                                                          'version': info['version']}, indent=1), encoding='utf-8')
    log(f'done: {info["name"]} {info["version"]} is in {inst}' +
        (f'; start "{info["name"]}" to play' if info['module'] == 'coop' else '; start TotK Recomp (or its VR shortcut) to play'))


def _remove(upstream, inst, log, event, cancel):
    info = INFO
    check_upstream(upstream, info)
    inst = Path(inst)
    check_install(inst)
    d = read_modules(inst)
    if info['module'] not in d['modules']:
        raise AddonError(f'{info["name"]} is not in {inst}')
    before = json.loads(json.dumps(d))
    del d['modules'][info['module']]
    write_modules(inst, d)
    installed = installed_infos(inst)
    log(f'removing {info["name"]} from {inst}; left: ' + (', '.join(installed[m]['name'] for m in installed) or 'none'))
    try:
        _rebuild(upstream, inst, installed, log, event, cancel)
    except BaseException:
        if (inst / STORE).is_dir():
            write_modules(inst, before)   # still installed (its payload copy stays for the retry)
        raise
    shutil.rmtree(inst / STORE / info['module'], ignore_errors=True)
    if info['module'] == 'coop':
        drop_desktop_entries(log)
    (ADDON / 'install.txt').unlink(missing_ok=True)
    (ADDON / 'addon-install.json').unlink(missing_ok=True)
    log(f'done: {info["name"]} removed from {inst}')


def remembered():
    try:
        return json.loads((ADDON / 'addon-install.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}


# ---- the window

def window(a):
    import queue
    import tkinter as tk
    from tkinter import filedialog, messagebox, ttk
    root = tk.Tk()
    root.title(f'{TITLE}: install')
    sv = Path(a.upstream) / 'installer' / 'vendor' / 'sv_ttk' / 'sv.tcl'
    if sv.is_file():
        try:
            root.tk.call('source', str(sv))
            root.tk.call('set_theme', 'dark')
        except tk.TclError:
            pass
    q = queue.Queue()
    f = ttk.Frame(root, padding=14)
    f.pack(fill='both', expand=True)
    rows = {}
    for i, (key, label, val) in enumerate((('upstream', 'TotK Recomp setup', a.upstream),
                                           ('install', 'Your TotK Recomp install', a.install))):
        ttk.Label(f, text=label).grid(row=i, column=0, sticky='w', pady=3)
        var = tk.StringVar(value=str(val or ''))
        ttk.Entry(f, textvariable=var, width=70).grid(row=i, column=1, sticky='ew', padx=8)
        def pick(v=var):
            d = filedialog.askdirectory(parent=root, initialdir=v.get() or str(Path.home()))
            if d:
                v.set(d)
                show_modules()
        ttk.Button(f, text='…', width=3, command=pick).grid(row=i, column=2)
        rows[key] = var
    status = ttk.Label(f, text='')
    status.grid(row=2, column=0, columnspan=3, sticky='w', pady=(10, 2))
    bar = ttk.Progressbar(f, mode='indeterminate')
    bar.grid(row=3, column=0, columnspan=3, sticky='ew')
    txt = tk.Text(f, height=18, width=110, state='disabled', wrap='none')
    txt.grid(row=4, column=0, columnspan=3, sticky='nsew', pady=8)
    f.columnconfigure(1, weight=1)
    f.rowconfigure(4, weight=1)
    btns = ttk.Frame(f)
    btns.grid(row=5, column=0, columnspan=3, sticky='e')
    go = ttk.Button(btns, text='Install', style='Accent.TButton')
    go.pack(side='right')
    rm = ttk.Button(btns, text='Remove')
    rm.pack(side='right', padx=8)
    busy = {'on': False, 'cancel': [], 'remove': False}

    def show_modules():
        d = read_modules(rows['install'].get()) if rows['install'].get() else {'modules': {}}
        names = [modules.MODULES[m]['title'] + ' ' + str(v.get('version')) for m, v in d['modules'].items() if m in modules.MODULES]
        status.configure(text=f'{TITLE} {INFO["version"]}. In this install: ' + (', '.join(names) or 'no add-on'))
        rm.configure(state='normal' if INFO['module'] in d['modules'] else 'disabled')

    def log(s):
        q.put(('log', s))

    def event(e):
        if e.get('type') == 'step':
            q.put(('status', f'{e.get("step")}: {e.get("state")}'))

    def work():
        try:
            install(rows['upstream'].get(), rows['install'].get(), log, event, busy['cancel'], remove=busy['remove'])
            q.put(('done', ''))
        except (AddonError, OSError, ValueError) as e:
            q.put(('fail', str(e)))

    def start(remove=False):
        if busy['on']:
            return
        if not all(rows[k].get() for k in rows):
            messagebox.showerror(TITLE, 'Fill in both folders.')
            return
        if remove and not messagebox.askyesno(TITLE, f'Take {TITLE} out of {rows["install"].get()}? The game is rebuilt without it.'):
            return
        busy['on'], busy['remove'] = True, remove
        go.configure(state='disabled')
        rm.configure(state='disabled')
        bar.start(12)
        threading.Thread(target=work, daemon=True).start()
    go.configure(command=start)
    rm.configure(command=lambda: start(True))

    def pump():
        try:
            while True:
                kind, s = q.get_nowait()
                if kind == 'log':
                    txt.configure(state='normal')
                    txt.insert('end', s + '\n')
                    txt.see('end')
                    txt.configure(state='disabled')
                elif kind == 'status':
                    status.configure(text=s)
                else:
                    busy['on'] = False
                    bar.stop()
                    go.configure(state='normal')
                    show_modules()
                    done = ('Removed.' if busy['remove'] else
                            f'Installed. Start "{TITLE}" to play.' if INFO['module'] == 'coop' else
                            'Installed. Start TotK Recomp, or its VR shortcut, to play.')
                    (messagebox.showinfo if kind == 'done' else messagebox.showerror)(TITLE, done if kind == 'done' else s)
        except queue.Empty:
            pass
        root.after(100, pump)

    def close():
        if busy['on'] and not messagebox.askyesno(TITLE, 'The install is running. Stop it and close?'):
            return
        for p in busy['cancel']:
            if p.poll() is None:
                if WIN:
                    import signal
                    p.send_signal(signal.CTRL_BREAK_EVENT)   # the installer's own cancel (its process group)
                else:
                    p.terminate()
        root.destroy()
    root.protocol('WM_DELETE_WINDOW', close)
    root.after(100, pump)
    try:
        check_upstream(a.upstream, INFO)
        show_modules()
    except AddonError as e:
        status.configure(text=str(e).splitlines()[0])
    root.mainloop()


def main():
    global INFO, TITLE
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--upstream', type=Path, required=True)
    ap.add_argument('--install', type=Path)
    ap.add_argument('--remove', action='store_true')
    ap.add_argument('--cli', action='store_true')
    a = ap.parse_args()
    try:
        INFO = addon_info()
    except AddonError as e:
        print(e, file=sys.stderr)
        return 1
    TITLE = INFO['name']
    r = remembered()
    a.install = a.install or (Path(r['install']) if r.get('install') else None) or recent_install()
    if not a.cli:
        window(a)
        return 0
    if not a.install:
        print('give --install <your TotK Recomp install>', file=sys.stderr)
        return 2
    try:
        install(a.upstream, a.install, print, remove=a.remove)
    except (AddonError, ValueError) as e:
        print(f'{TITLE}: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
