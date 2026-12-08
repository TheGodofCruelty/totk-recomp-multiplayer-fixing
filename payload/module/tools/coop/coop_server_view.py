#!/usr/bin/env python3
"""coop_server_view.py (TASK-116): a window that shows who is on a co-op server (totk-coop-server) right now: each player's
id, name, character, map, when they connected and from which address, and the last joins and leaves. TASK-117: which
player is the world reference (whose clock, weather and Blood Moons everyone follows), and the session's Blood Moons and rests. It asks
the server's status port (runtime/coop_relay.c relay_status, default the game port + 1 = 5579) every two seconds.
PROP-013: the server copies its world (catch-up + beaten list) before each join, the newest 100 kept; on the server PC itself
this window can roll the world back to one of those copies, or reset it (empty: the next first player's save starts it), over
the server's control port (status port + 1 = 5580, bound to 127.0.0.1 only). Both disconnect every player first and keep a
copy of the world as it was, so they can be undone.

  totk-coop-server-view [<server>[:<status port>]]     (the setup's wrapper; or python3 coop_server_view.py ...)
  totk-coop-server-view --once <server>[:<port>]       print the status as text and exit (no window)
  totk-coop-server-view --backups | --reset | --rollback <backup> [<server>[:<status port>]]   the same without a window
                                                       (on the server PC; for a server with no screen, e.g. over ssh)

The last address is remembered in ~/.config/totk-coop-server-view.json.

TASK-143 (Saito, 2026-12-02): the same window is also the **server app**: one portable folder (the setup's server/, copied
anywhere, e.g. ~/gameservers/totk-coop-server) that holds the server program, this window and the world, with
no systemd service. In app mode the window runs totk-coop-server itself as its child process, with Start / Stop / Restart:

  totk-coop-server-app                 (= coop_server_view.py --app: the folder is the one this file is in)
  totk-coop-server-app --add-to-menu   the app-menu entry "TotK Co-op Server" for this folder
  settings: <folder>/server.json (game port, status port, world folder); world: <folder>/world (catchup.txt, beaten.txt,
  backups/), log: <folder>/world/server.log

Why a child process and not the relay in-process: the relay is C (runtime/coop_relay.c) and this window is Python; the
program is the same one the relay tests and the CLI use, and a crash in it can't take the window with it. The child runs
with --stdin-control (TASK-150, Linux and Windows alike: Windows has no SIGTERM for a window-less child): Stop = "stop" on its
stdin (the world, catchup.txt and beaten.txt, is written; every player's connection closes, so their HUD label goes Offline,
TASK-142); Restart = Stop + Start with the same world. If the window dies its end of the pipe closes, which stops the child
the same way, so it never outlives the app without saving.
"""
import argparse
import json
import os
import signal
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
SETUP = HERE.parent.parent
# the setup's copy, or (TASK-143) the portable server folder's own copy beside this file
SUN_VALLEY = next((p for p in (SETUP / 'installer' / 'vendor' / 'sv_ttk' / 'sv.tcl', HERE / 'sv_ttk' / 'sv.tcl') if p.is_file()),
                  HERE / 'sv_ttk' / 'sv.tcl')
CONF = (Path(os.environ.get('APPDATA') or Path.home()) if os.name == 'nt' else Path.home() / '.config') / 'totk-coop-server-view.json'
STATUS_PORT = 5579   # totk-coop-server's default: its game port 5578 + 1
POLL_S = 2.0


def parse_target(text):
    text = text.strip()
    host, _, port = text.rpartition(':') if text.count(':') == 1 else (text, '', '')
    return (host or text), int(port) if port.isdigit() else STATUS_PORT


def fetch(host, port, timeout=3.0):
    """The status as {'proto', 'max', 'started', 'now', 'players': [...], 'events': [...]}; raises OSError."""
    data = b''
    with socket.create_connection((host, port), timeout=timeout) as s:
        s.settimeout(timeout)
        while (d := s.recv(65536)):
            data += d
    st = {'players': [], 'events': [], 'ref': -1, 'blood_moons': 0, 'rests': 0, 'progress': 0, 'beaten': 0}
    for line in data.decode('utf-8', 'replace').splitlines():
        f = line.split('\t')
        if f[0] == 'S' and len(f) >= 5:
            st.update(proto=int(f[1]), max=int(f[2]), started=int(f[3]), now=int(f[4]))
        elif f[0] == 'p' and len(f) >= 7:
            st['players'].append(dict(id=int(f[1]), since=int(f[2]), addr=f[3], map=f[4], name=f[5], chr=f[6]))
        elif f[0] == 'r' and len(f) >= 4:   # TASK-117
            st.update(ref=int(f[1]), blood_moons=int(f[2]), rests=int(f[3]))
        elif f[0] == 'k' and len(f) >= 3:   # TASK-118: the catch-up the server keeps
            st.update(progress=int(f[1]), beaten=int(f[2]))
        elif f[0] == 'e' and len(f) >= 3:
            st['events'].append((int(f[1]), f[2]))
    if 'proto' not in st:
        raise OSError('not a co-op server status port')
    return st


def control(port, cmd, timeout=15.0):
    """PROP-013: one command to this PC's server control port (127.0.0.1 only); its reply lines. Raises OSError."""
    data = b''
    with socket.create_connection(('127.0.0.1', port), timeout=timeout) as s:
        s.settimeout(timeout)
        s.sendall((cmd + '\n').encode())
        while (d := s.recv(65536)):
            data += d
    return data.decode('utf-8', 'replace').splitlines()


def is_this_pc(host):
    """The server is on this PC: its address is one of ours (a socket can bind to it)."""
    try:
        ip = socket.gethostbyname(host)
        if ip.startswith('127.'):
            return True
        with socket.socket() as s:
            s.bind((ip, 0))
        return True
    except OSError:
        return False


def backup_rows(lines):
    """(name, when, what, size) per backup, newest first, from the control port's 'list'."""
    out = []
    for l in lines:
        f = l.split('\t')
        if f[0] != 'b' or len(f) < 3:
            continue
        name = f[1]
        stem = name[:-4]
        parts = stem.split('-', 2)
        when, what = stem, ''
        if len(parts) >= 2 and len(parts[0]) == 8 and len(parts[1].split('.')[0]) == 6:
            d, t = parts[0], parts[1].split('.')[0]   # HHMMSS[.mmm]
            when = f'{d[6:8]}.{d[4:6]}.{d[0:4]} {t[0:2]}:{t[2:4]}:{t[4:6]}'
            why = parts[2] if len(parts) > 2 else ''
            if why.startswith('before-reset'):
                what = 'before a reset'
            elif why.startswith('before-rollback'):
                what = 'before a rollback'
            elif why.startswith('p') and '-' in why:
                pid, addr = why[1:].split('-', 1)
                what = f'before player {pid} joined ({addr.replace("_", ".")})'
            else:
                what = why
        size = int(f[2]) if f[2].lstrip('-').isdigit() else -1
        out.append((name, when, what, f'{size / 1024:.0f} KiB' if size >= 0 else '?'))
    return out


GAME_PORT = 5578          # totk_coop_server.c DEFAULT_PORT
APP_SETTINGS = 'server.json'
LOG_MAX = 5 << 20         # server.log is moved to server.log.1 past this at a Start (one old one kept)
STOP_WAIT_S = 20          # a stop writes catchup.txt (a few hundred KiB): seconds before a stuck server is killed


def app_settings(folder):
    """The app folder's settings: {'port', 'status_port', 'world'} (status 0 = port + 1, world relative to the folder)."""
    d = {'port': GAME_PORT, 'status_port': 0, 'world': 'world'}
    try:
        d.update(json.loads((Path(folder) / APP_SETTINGS).read_text()))
    except (OSError, ValueError):
        pass
    return d


def save_app_settings(folder, d):
    (Path(folder) / APP_SETTINGS).write_text(json.dumps(d, indent=1) + '\n')


def status_port_of(d):
    return int(d['status_port']) or int(d['port']) + 1


def world_dir(folder, d):
    w = Path(os.path.expanduser(str(d['world'])))
    return w if w.is_absolute() else Path(folder) / w


class ServerProcess:
    """TASK-143: totk-coop-server run as this app's child, its world in the app folder. No window here (tests use it)."""

    def __init__(self, folder, binary=None):
        self.folder = Path(folder)
        self.binary = Path(binary) if binary else self.folder / SERVER_EXE
        self.proc = None
        self.exit_note = ''   # why it stopped on its own (exit code + the log's last lines), for the window

    def settings(self):
        return app_settings(self.folder)

    def running(self):
        return self.proc is not None and self.proc.poll() is None

    def log_path(self):
        return world_dir(self.folder, self.settings()) / 'server.log'

    def start(self):
        """Start it; returns '' or why not. The world folder is made if missing (a fresh world: the first player starts it)."""
        if self.running():
            return ''
        if not os.access(self.binary, os.X_OK):
            return f'no server program at {self.binary}'
        d = self.settings()
        world = world_dir(self.folder, d)
        world.mkdir(parents=True, exist_ok=True)
        log = world / 'server.log'
        if log.is_file() and log.stat().st_size > LOG_MAX:
            log.replace(log.with_name('server.log.1'))
        out = open(log, 'a', encoding='utf-8')
        sp = status_port_of(d)
        self.exit_note = ''
        # the control port (reset/rollback, 127.0.0.1 only) is the program's default: status port + 1
        # TASK-150: --stdin-control ("stop" or this app's end closes the pipe: the world is written); no console on Windows
        kw = {'creationflags': subprocess.CREATE_NO_WINDOW} if os.name == 'nt' else {}
        self.proc = subprocess.Popen([str(self.binary), '--port', str(int(d['port'])), '--status-port', str(sp),
                                      '--state-dir', str(world), '--stdin-control'], stdin=subprocess.PIPE, stdout=out,
                                     stderr=subprocess.STDOUT, close_fds=True, **kw)
        out.close()
        self.log_from = log.stat().st_size if log.is_file() else 0
        return ''

    def check_exit(self):
        """'' while running or stopped by us; else (once) why it stopped by itself."""
        if self.proc is None or self.proc.poll() is None:
            return ''
        code, self.proc = self.proc.returncode, None
        try:
            with open(self.log_path(), 'rb') as f:
                f.seek(getattr(self, 'log_from', 0))
                tail = f.read().decode('utf-8', 'replace').strip().splitlines()[-3:]
        except OSError:
            tail = []
        self.exit_note = f'The server stopped by itself (exit code {code}).' + ('\n' + '\n'.join(tail) if tail else '')
        return self.exit_note

    def stop(self):
        """"stop" on its stdin: the server writes its world (catchup.txt, beaten.txt) and ends; every player is disconnected.
        Returns '' or a note when it had to be killed (the world as of its last 30 s save)."""
        p, self.proc = self.proc, None
        if p is None or p.poll() is not None:
            return ''
        try:
            p.stdin.write(b'stop\n')
            p.stdin.close()
        except OSError:   # it is ending already
            pass
        try:
            p.wait(timeout=STOP_WAIT_S)
            return ''
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            return f'The server did not stop within {STOP_WAIT_S} s and was killed: the world is as of its last save (30 s).'

    def restart(self):
        return self.stop() or self.start()


DESKTOP_NAME = 'totk-coop-server.desktop'
SERVER_EXE = 'totk-coop-server.exe' if os.name == 'nt' else 'totk-coop-server'


def add_to_menu(folder):
    """The app-menu entry 'TotK Co-op Server' for this folder's app (Linux, XDG)."""
    apps = Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share') / 'applications'
    apps.mkdir(parents=True, exist_ok=True)
    exe = str(Path(folder) / 'totk-coop-server-app')
    q = '"' + exe.replace('\\', '\\\\').replace('"', '\\"').replace('$', '\\$').replace('`', '\\`') + '"'
    path = apps / DESKTOP_NAME
    path.write_text('[Desktop Entry]\nType=Application\nName=TotK Co-op Server\n'
                    'Comment=Run the TotK co-op server (Start / Stop / Restart, players, world backups)\n'
                    f'Exec={q}\nIcon=network-server\nTerminal=false\nCategories=Game;Network;\n', encoding='utf-8')
    path.chmod(0o755)
    return path


def span(s):
    s = max(0, int(s))
    return f'{s // 3600}h {s % 3600 // 60:02d}m' if s >= 3600 else f'{s // 60}m {s % 60:02d}s'


def character(c):
    return {'': 'Link', 'zelda_dress': 'Zelda (dress)'}.get(c, c.replace('_', ' ').title())


def rows(st):
    """(id, name, character, map, connected, address) per player."""
    out = []
    for p in sorted(st['players'], key=lambda p: p['id']):
        when = time.strftime('%H:%M', time.localtime(p['since']))
        name = (p['name'] or '(no name yet)') + (' · world reference' if p['id'] == st.get('ref', -1) else '')
        out.append((p['id'], name, character(p['chr']), p['map'] or '-',
                    f"{when} ({span(st['now'] - p['since'])})", p['addr']))
    return out


def summary(st):
    return (f"co-op version {st['proto']} · up {span(st['now'] - st['started'])} · "
            f"{len(st['players'])} of {st['max']} players · "
            f"Blood Moons {st.get('blood_moons', 0)} · rests {st.get('rests', 0)} · "
            f"catch-up {st.get('progress', 0)} progress values, {st.get('beaten', 0)} beaten enemies")


def load_conf():
    try:
        return json.loads(CONF.read_text())
    except (OSError, ValueError):
        return {}


def save_conf(c):
    try:
        CONF.parent.mkdir(parents=True, exist_ok=True)
        CONF.write_text(json.dumps(c, indent=1))
    except OSError:
        pass


def window(target, app=None):
    """The window; app (TASK-143): a ServerProcess this window runs (the server bar replaces the address row)."""
    import tkinter as tk
    from tkinter import ttk
    root = tk.Tk()
    root.title('TotK Co-op Server')
    root.minsize(840, 420)
    if SUN_VALLEY.is_file():
        try:
            root.tk.call('source', str(SUN_VALLEY))   # Sun Valley, as the launcher and installer windows
            ttk.Style(root).theme_use('sun-valley-dark')
        except tk.TclError:
            pass
    f = ttk.Frame(root, padding=14)
    f.pack(fill='both', expand=True)
    f.columnconfigure(1, weight=1)
    f.rowconfigure(3, weight=1)
    f.rowconfigure(5, weight=1)
    addr = tk.StringVar(value=target)
    if app is None:
        ttk.Label(f, text='Server').grid(row=0, column=0, sticky='w')
        e = ttk.Entry(f, textvariable=addr)
        e.grid(row=0, column=1, sticky='ew', padx=8)
    state = tk.StringVar(value='')
    ttk.Label(f, textvariable=state).grid(row=1, column=0, columnspan=3, sticky='w', pady=(10, 6))
    ttk.Label(f, text='Players').grid(row=2, column=0, sticky='w')
    cols = ('id', 'name', 'character', 'map', 'connected', 'address')
    heads = ('Id', 'Player', 'Character', 'Map', 'Connected', 'Address')
    widths = (40, 230, 120, 160, 120, 130)
    tree = ttk.Treeview(f, columns=cols, show='headings', height=4)
    for c, h, w in zip(cols, heads, widths):
        tree.heading(c, text=h)
        tree.column(c, width=w, stretch=c in ('name', 'map'), anchor='w')
    tree.grid(row=3, column=0, columnspan=3, sticky='nsew', pady=(4, 10))
    ttk.Label(f, text='Last joins and leaves').grid(row=4, column=0, columnspan=2, sticky='w')
    events = tk.Listbox(f, height=8, activestyle='none', borderwidth=0, highlightthickness=0)
    events.grid(row=5, column=0, columnspan=3, sticky='nsew', pady=(4, 0))

    # PROP-013: the server's world backups, rollback and reset (only on the server PC: the control port is 127.0.0.1)
    from tkinter import messagebox
    bar = ttk.Frame(f)
    bar.grid(row=6, column=0, columnspan=3, sticky='ew', pady=(12, 0))
    ctl_note = tk.StringVar(value='')
    ttk.Label(bar, textvariable=ctl_note).pack(side='left')

    def ctl_port():
        return parse_target(addr.get())[1] + 1

    def ctl(cmd):
        try:
            return control(ctl_port(), cmd)
        except OSError as x:
            messagebox.showerror('TotK Co-op Server', f'The server on this PC does not answer on 127.0.0.1:{ctl_port()} ({x}).\n'
                                 'Is it a server with a state folder (backups need one)?', parent=root)
            return None

    def players_now():
        st = box['st']
        return len(st['players']) if st else 0

    def reset():
        n = players_now()
        if not messagebox.askyesno('Reset the server world', 'Reset the server\'s world to EMPTY?\n\n'
                                   f'{"All " + str(n) + " players will be disconnected. " if n else ""}The next first player\'s save '
                                   'starts the world again. A copy of the world as it is now is kept (Backups), so this can be undone.',
                                   icon='warning', parent=root):
            return
        r = ctl('reset')
        if r:
            messagebox.showinfo('TotK Co-op Server', '\n'.join(r), parent=root)

    def backups_window():
        w = tk.Toplevel(root)
        w.title('Server world backups')
        w.minsize(640, 360)
        g = ttk.Frame(w, padding=12)
        g.pack(fill='both', expand=True)
        g.columnconfigure(0, weight=1)
        g.rowconfigure(1, weight=1)
        info = tk.StringVar(value='')
        ttk.Label(g, textvariable=info).grid(row=0, column=0, sticky='w', pady=(0, 6))
        bt = ttk.Treeview(g, columns=('when', 'what', 'size'), show='headings', height=14, selectmode='browse')
        for c, h, wd in (('when', 'Saved', 150), ('what', 'The world as it was', 330), ('size', 'Size', 80)):
            bt.heading(c, text=h)
            bt.column(c, width=wd, stretch=c == 'what', anchor='w')
        bt.grid(row=1, column=0, sticky='nsew')
        sb = ttk.Scrollbar(g, orient='vertical', command=bt.yview)
        sb.grid(row=1, column=1, sticky='ns')
        bt.configure(yscrollcommand=sb.set)

        def refresh():
            bt.delete(*bt.get_children())
            r = ctl('list')
            if r is None:
                return
            rows_ = backup_rows(r)
            for name, when, what, size in rows_:
                bt.insert('', 'end', iid=name, values=(when, what, size))
            k = [l.split('\t') for l in r if l.startswith('k\t')]
            now = f'now: {k[0][1]} progress values, {k[0][2]} beaten enemies · ' if k else ''
            info.set(f'{now}{len(rows_)} backups (the newest {k[0][3] if k else 100} are kept; one before each join)')

        def rollback():
            sel = bt.selection()
            if not sel:
                return
            name = sel[0]
            when, what = bt.set(name, 'when'), bt.set(name, 'what')
            n = players_now()
            if not messagebox.askyesno('Roll back the server world', f'Roll the server\'s world back to {when}\n({what})?\n\n'
                                       f'{"All " + str(n) + " players will be disconnected. " if n else ""}A copy of the world as '
                                       'it is now is kept first, so this can be undone. Players whose own saves are further on '
                                       'bring that progress back when they join (progress beats no progress): load an older save '
                                       'before joining if that is what went wrong.', icon='warning', parent=w):
                return
            r = ctl('rollback ' + name)
            if r:
                messagebox.showinfo('TotK Co-op Server', '\n'.join(r), parent=w)
            refresh()

        bb = ttk.Frame(g)
        bb.grid(row=2, column=0, columnspan=2, sticky='ew', pady=(10, 0))
        ttk.Button(bb, text='Roll back to the selected one', command=rollback).pack(side='left')
        ttk.Button(bb, text='Refresh', command=refresh).pack(side='left', padx=8)
        ttk.Button(bb, text='Close', command=w.destroy).pack(side='right')
        refresh()

    reset_b = ttk.Button(bar, text='Reset world...', command=reset)
    reset_b.pack(side='right')
    back_b = ttk.Button(bar, text='Backups / roll back...', command=backups_window)
    back_b.pack(side='right', padx=8)

    def ctl_state():
        host = parse_target(addr.get())[0] if addr.get().strip() else ''
        here = bool(host) and is_this_pc(host)
        for b in (reset_b, back_b):
            b.state(['!disabled'] if here else ['disabled'])
        ctl_note.set('' if here or not host else 'Backups, rollback and reset: open this window on the server PC itself')

    box = {'st': None, 'err': None, 'busy': False}

    def poll():
        if not addr.get().strip():
            box['st'], box['err'], box['busy'] = None, None, False
            return
        host, port = parse_target(addr.get())
        try:
            box['st'], box['err'] = fetch(host, port), None
        except (OSError, ValueError) as x:
            box['st'], box['err'] = None, f'{host}:{port}: {x}'
        box['busy'] = False

    def tick():
        if not box['busy']:
            box['busy'] = True
            threading.Thread(target=poll, daemon=True).start()
        st, err = box['st'], box['err']
        if not addr.get().strip():
            state.set("Type the server's address (its status port is the game port + 1, 5579 by default)")
        elif err and app is not None and not app.running():
            state.set('The server is stopped: press Start')
            tree.delete(*tree.get_children())
        elif err:
            state.set(f'Not reachable: {err}')
            tree.delete(*tree.get_children())
        elif st:
            state.set(summary(st))
            tree.delete(*tree.get_children())
            for r in rows(st):
                tree.insert('', 'end', values=r)
            events.delete(0, 'end')
            for at, text in reversed(st['events']):   # newest first
                events.insert('end', f"{time.strftime('%d %b %H:%M:%S', time.localtime(at))}   {text}")
        root.after(int(POLL_S * 1000), tick)

    def connect(_=None):
        box['st'] = box['err'] = None
        state.set('Asking ...')
        if app is None:
            save_conf({'server': addr.get().strip()})
        ctl_state()

    if app is None:
        ttk.Button(f, text='Connect', command=connect).grid(row=0, column=2, sticky='e')
        e.bind('<Return>', connect)
    else:
        server_bar(root, f, app, addr, box, state, connect)
    connect()
    root.after(100, tick)
    root.mainloop()


def server_bar(root, f, app, addr, box, state, connect):
    """TASK-143: the app's top bar: this PC's server, running or not, Start / Stop / Restart, Settings; and the close prompt."""
    import tkinter as tk
    from tkinter import ttk, messagebox
    bar = ttk.Frame(f)
    bar.grid(row=0, column=0, columnspan=3, sticky='ew')
    bar.columnconfigure(1, weight=1)
    run = tk.StringVar(value='')
    where = tk.StringVar(value='')
    ttk.Label(bar, text="This PC's server:").grid(row=0, column=0, sticky='w')
    ttk.Label(bar, textvariable=run).grid(row=0, column=1, sticky='w', padx=8)
    ttk.Label(bar, textvariable=where).grid(row=1, column=0, columnspan=6, sticky='w', pady=(4, 0))
    busy = {'on': False}

    def point_at_server():
        addr.set(f'127.0.0.1:{status_port_of(app.settings())}')
        connect()

    def players_now():
        return len(box['st']['players']) if box['st'] else 0

    def ok_to_drop(what):
        n = players_now()
        return not n or messagebox.askyesno('TotK Co-op Server', f'{n} player{"s" if n != 1 else ""} connected - {what}?\n\n'
                                            'The world is saved first; every player is disconnected.', parent=root)

    def in_thread(job, after=None):
        """Stop/Restart wait for the server to write its world: off the Tk thread, buttons off meanwhile."""
        busy['on'] = True
        refresh()

        def go():
            note = job()
            root.after(0, done, note)

        def done(note):
            busy['on'] = False
            if note:
                messagebox.showwarning('TotK Co-op Server', note, parent=root)
            point_at_server()
            refresh()
            if after:
                after()
        threading.Thread(target=go, daemon=True).start()

    def start():
        why = app.start()
        if why:
            messagebox.showerror('TotK Co-op Server', f'Cannot start the server: {why}', parent=root)
        point_at_server()
        refresh()

    def stop():
        if ok_to_drop('stop the server'):
            run.set('Stopping (saving the world) ...')
            in_thread(app.stop)

    def restart():
        if ok_to_drop('restart the server'):
            run.set('Restarting (saving the world) ...')
            in_thread(app.restart)

    def settings():
        d = app.settings()
        w = tk.Toplevel(root)
        w.title('Server settings')
        w.transient(root)
        g = ttk.Frame(w, padding=12)
        g.pack(fill='both', expand=True)
        g.columnconfigure(1, weight=1)
        port = tk.StringVar(value=str(d['port']))
        sport = tk.StringVar(value=str(d['status_port'] or ''))
        world = tk.StringVar(value=str(d['world']))
        for i, (label, var, hint) in enumerate((('Game port', port, f'players join here (default {GAME_PORT})'),
                                                 ('Status port', sport, 'the window reads it; empty = game port + 1 '
                                                  '(reset/rollback use status port + 1, this PC only)'),
                                                 ('World folder', world, 'catchup.txt, beaten.txt, backups/, server.log; '
                                                  'relative = inside the app folder'))):
            ttk.Label(g, text=label).grid(row=2 * i, column=0, sticky='w', pady=(8 if i else 0, 0))
            ttk.Entry(g, textvariable=var, width=40).grid(row=2 * i, column=1, sticky='ew', padx=8, pady=(8 if i else 0, 0))
            ttk.Label(g, text=hint).grid(row=2 * i + 1, column=1, sticky='w', padx=8)

        def save():
            try:
                nd = {'port': int(port.get()), 'status_port': int(sport.get() or 0), 'world': world.get().strip() or 'world'}
                if not (0 < nd['port'] < 65535 and 0 <= nd['status_port'] < 65535):
                    raise ValueError
            except ValueError:
                messagebox.showerror('Server settings', 'Ports are numbers from 1 to 65534.', parent=w)
                return
            save_app_settings(app.folder, nd)
            w.destroy()
            refresh()
            if app.running() and nd != d and messagebox.askyesno(
                    'Server settings', 'Restart the server now so the new settings apply?', parent=root):
                restart()
        b = ttk.Frame(g)
        b.grid(row=6, column=0, columnspan=2, sticky='e', pady=(12, 0))
        ttk.Button(b, text='Save', command=save).pack(side='left')
        ttk.Button(b, text='Cancel', command=w.destroy).pack(side='left', padx=(8, 0))

    start_b = ttk.Button(bar, text='Start', command=start)
    stop_b = ttk.Button(bar, text='Stop', command=stop)
    restart_b = ttk.Button(bar, text='Restart', command=restart)
    set_b = ttk.Button(bar, text='Settings...', command=settings)
    for i, b in enumerate((start_b, stop_b, restart_b, set_b)):
        b.grid(row=0, column=2 + i, padx=(8 if i else 0, 0))

    def refresh():
        d = app.settings()
        on = app.running()
        if not busy['on']:
            run.set(f'Running · players join on port {int(d["port"])}' if on else 'Stopped')
        start_b.state(['disabled'] if on or busy['on'] else ['!disabled'])
        for b in (stop_b, restart_b):
            b.state(['!disabled'] if on and not busy['on'] else ['disabled'])
        where.set(f'World: {world_dir(app.folder, d)}')

    def watch():
        if not busy['on']:
            note = app.check_exit()
            if note:
                refresh()
                messagebox.showerror('TotK Co-op Server', note + f'\n\nLog: {app.log_path()}', parent=root)
        refresh()
        root.after(1000, watch)

    def close():
        """Saito's choice: with players on, ask first; a running server is always stopped (world saved) before quitting."""
        if busy['on']:
            return
        if app.running():
            if not ok_to_drop('stop the server and quit'):
                return
            run.set('Stopping (saving the world) ...')
            in_thread(app.stop, after=root.destroy)
        else:
            root.destroy()
    root.protocol('WM_DELETE_WINDOW', close)
    # SIGTERM / SIGINT to the app (logout, shutdown, Ctrl-C): stop the server (it saves) and quit, no questions
    def on_signal(*_):
        root.after(0, lambda: (app.stop(), root.destroy()))
    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)
    point_at_server()
    refresh()
    root.after(1000, watch)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('server', nargs='?', help='<host>[:<status port>] (default: the last one used)')
    ap.add_argument('--app', action='store_true', help='TASK-143: the server app: run the server in this file\'s folder '
                    '(totk-coop-server, server.json, world/) with Start / Stop / Restart; it starts at once')
    ap.add_argument('--folder', type=Path, default=HERE, help='with --app / --add-to-menu: the app folder (default: this file\'s)')
    ap.add_argument('--no-start', action='store_true', help='with --app: open with the server stopped')
    ap.add_argument('--add-to-menu', action='store_true', help='add the app-menu entry "TotK Co-op Server" for the app folder')
    ap.add_argument('--once', action='store_true', help='print the status and exit')
    ap.add_argument('--backups', action='store_true', help='list the server\'s world backups (on the server PC)')
    ap.add_argument('--reset', action='store_true', help='reset the server\'s world to empty (on the server PC; disconnects everyone)')
    ap.add_argument('--rollback', metavar='BACKUP', help='roll the world back to BACKUP (a name from --backups; disconnects everyone)')
    a = ap.parse_args()
    if a.add_to_menu:
        if os.name == 'nt':   # TASK-150: the setup's "TotK Recomp Multiplayer Server.exe" is the app (pin it to Start yourself)
            print('Windows: start the app with "TotK Recomp Multiplayer Server.exe" in the setup folder (right-click > Pin to Start)')
            return
        print(f'app-menu entry: {add_to_menu(a.folder.resolve())}')
        return
    if a.app:   # TASK-143
        app = ServerProcess(a.folder.resolve())
        if not a.no_start:
            why = app.start()
            if why:
                print(f'totk-coop-server-app: cannot start the server: {why}', file=sys.stderr)
        window('', app)
        app.stop()   # the window is gone (closed, or Tk ended): never leave the server running unsaved
        return
    target = a.server or load_conf().get('server') or ''
    if a.backups or a.reset or a.rollback:   # PROP-013, no window
        port = parse_target(target or '127.0.0.1')[1] + 1
        cmd = 'list' if a.backups else 'reset' if a.reset else 'rollback ' + a.rollback
        try:
            r = control(port, cmd)
        except OSError as x:
            sys.exit(f'127.0.0.1:{port}: {x} (run this on the server PC; the server needs a state folder)')
        if a.backups:
            for name, when, what, size in backup_rows(r):
                print(f'{name}  {when}  {what}  {size}')
            for l in r:
                if l.startswith('k\t'):
                    k = l.split('\t')
                    print(f'now: {k[1]} progress values, {k[2]} beaten enemies (the newest {k[3]} backups are kept)')
        else:
            print('\n'.join(r))
            if not r or not r[0].startswith('ok'):
                sys.exit(1)
        return
    if a.once:
        if not target:
            sys.exit('which server? totk-coop-server-view --once <host>[:<status port>]')
        try:
            st = fetch(*parse_target(target))
        except OSError as x:
            sys.exit(f'{target}: {x}')
        print(summary(st))
        for r in rows(st):
            print('  ' + '  '.join(str(v) for v in r))
        for at, text in st['events']:
            print(f"  {time.strftime('%H:%M:%S', time.localtime(at))} {text}")
        return
    window(target)


if __name__ == '__main__':
    main()
