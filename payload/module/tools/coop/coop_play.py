#!/usr/bin/env python3
"""coop_play.py: play co-op (scope-shared-world.md; Josh 2026-11-24; TASK-090/091 Saito 2026-11-29).

  coop_play.py host --player NAME [options]           host a co-op game with this player's own save
  coop_play.py join HOST_IP --player NAME [options]   join a host's game with this player's own save
  coop_play.py status [options]                       this profile: its beaten list, its slot backups

Around the game, with coop_session.py doing the save work inside the profile (TASK-090/091, Saito 2026-11-29: the save
slots are written only by --new-game, and then only by the game; TASK-109, Saito 2026-11-30: no shared co-op save, each
local save keeps its own beaten list, <profile>/coop-beaten.txt):
  1. before: `start` (host) or `join` (guest) checks the player's co-op profile (default <install>/profile-coop, or the one
     --new-game made). Its own save and its own beaten list are played as they are; a profile without a co-op save stops
     with a message to use --new-game;
  2. the game, with that profile, TOTK_COOP (host:<port> / join:<ip>:<port>) and TOTK_COOP_PROGRESS=1: what the others have
     done reaches this game live (coop_progress.c: the host's join snapshot with its rewards, then every change);
  3. while it runs: each time the game writes a save slot (an autosave), `checkpoint` backs the slot up in the profile
     (<profile>/coop-backups/, the newest few);
  4. after: `end` (the same, once more).

Options: --install DIR (the co-op install: its ./totk and romfs; default: remembered, else asked), --profile DIR (remembered per install),
--port N (5578), --python EXE
(for coop_session.py; default this one), --session PATH (coop_session.py), --game-args "...", --character ID (this session
only: how the others see you, link, zelda, zelda_dress, riju, tulin or purah; without it the game's F1 > Game modifications >
Co-op character row decides, which is remembered in totk.ini). Settings given once are remembered in ~/.config/totk-coop.json
(Windows: %APPDATA%\\totk-coop.json). --stop-on-stdin (the launcher on Windows): "stop" on stdin closes the game.

--new-game (Saito 2026-11-29): the player starts a new co-op character in an empty profile (default <install>/profile-coop-new),
from the save just after the prologue (the wake spot on the Great Sky Island, tools/coop/new-start/): choose Continue at the
title. Host or guest, in any order; there is no save id to match. That profile is then remembered for the install, so later
sessions (without --new-game) play it. Its beaten list starts empty. (--share, from before TASK-109, is accepted and ignored.)
"""
import json, os, platform, shlex, shutil, signal, struct, subprocess, sys, threading, time

WIN = os.name == 'nt'
# TASK-150: Windows keeps settings in %APPDATA% (Linux: ~/.config as before)
CONF = os.path.join(os.environ.get('APPDATA') or os.path.expanduser('~'), 'totk-coop.json') if WIN else \
    os.path.expanduser('~/.config/totk-coop.json')
GAME_EXE = 'totk.exe' if WIN else 'totk'
HERE = os.path.dirname(os.path.abspath(__file__))


def load_conf():
    try:
        return json.load(open(CONF))
    except (OSError, ValueError):
        return {}


def save_conf(c):
    os.makedirs(os.path.dirname(CONF), exist_ok=True)
    json.dump(c, open(CONF, 'w'), indent=1)


def opt(args, name, default=None):
    if name in args:
        i = args.index(name)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


def die(msg, code=1):
    print('totk-coop: ' + msg, file=sys.stderr)
    sys.exit(code)


def make_profile(install, profile):
    """A new co-op-only profile: an account file and its user folder, which the game would only make on its first boot
    (save/<the two halves of account.uid as little-endian hex, second first>). (The old figure libraries, link-*.bin, are
    gone with PROP-010: the other players are real game actors.)"""
    os.makedirs(profile, exist_ok=True)
    uid_path = os.path.join(profile, 'account.uid')
    if not os.path.isfile(uid_path):
        open(uid_path, 'wb').write(os.urandom(16))
    lo, hi = struct.unpack('<QQ', open(uid_path, 'rb').read(16))
    os.makedirs(os.path.join(profile, 'save', '%016x%016x' % (hi, lo)), exist_ok=True)


# Every new start begins after the prologue (Saito, 2026-11-29): a --new-game profile gets this save in its first slot, a game
# saved at the wake spot on the Great Sky Island right after the opening (Josh's game, co-op world backup 20261128-212358,
# 342.8 2385.8 1756.1; checked in game by Saito). Continue at the title loads it. It is the only save the co-op ever puts in
# a profile (TASK-090).
NEW_START = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'new-start')


def start_from_template(profile):
    """Put the new-start save into the profile's first slot (the profile has none yet). Returns the slot, or None."""
    uid_path = os.path.join(profile, 'account.uid')
    if not os.path.isdir(NEW_START) or not os.path.isfile(uid_path):
        return None
    lo, hi = struct.unpack('<QQ', open(uid_path, 'rb').read(16))
    slot = os.path.join(profile, 'save', '%016x%016x' % (hi, lo), 'slot_00')
    os.makedirs(slot, exist_ok=True)
    for f in os.listdir(NEW_START):
        shutil.copy2(os.path.join(NEW_START, f), os.path.join(slot, f))
    now = time.time()
    os.utime(os.path.join(slot, 'progress.sav'), (now, now))
    return slot


def close_game(game):
    """Ask the game to quit the way it handles itself (it saves nothing on its own; the slots are what the game wrote):
    Linux SIGINT; Windows WM_CLOSE to its windows (TASK-150: Windows has no SIGINT for another process; WM_CLOSE is
    the game's own close path, gfx_window_win.c / loadwin_win.c)."""
    if game.poll() is not None:
        return
    if not WIN:
        game.send_signal(signal.SIGINT)
        return
    import ctypes
    from ctypes import wintypes
    user32 = ctypes.WinDLL('user32', use_last_error=True)
    proc_t = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def each(hwnd, _):
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        if pid.value == game.pid:
            user32.PostMessageW(hwnd, 0x0010, 0, 0)   # WM_CLOSE
        return True
    user32.EnumWindows(proc_t(each), 0)


def stdin_stop(stop):
    """--stop-on-stdin (the launcher on Windows): a line "stop" on stdin, or stdin closing (the launcher ended), sets stop."""
    try:
        for line in sys.stdin:
            if line.strip() == 'stop':
                break
    except (OSError, ValueError):
        pass
    stop.set()


def newest_slot(profile):
    best = (0, None)
    for root, _dirs, files in os.walk(os.path.join(profile, 'save')):
        if 'progress.sav' in files and os.path.basename(root).startswith('slot_'):
            m = os.path.getmtime(os.path.join(root, 'progress.sav'))
            best = max(best, (m, root))
    return best


def main():
    a = sys.argv[1:]
    if not a or a[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    c = load_conf()
    # The profile belongs to an install (TASK-067's play test: --install U-017 started with U-012's remembered profile,
    # because one 'profile' was remembered whatever the install). Profiles are remembered per install ('profiles');
    # an older file's single 'profile' is taken as its remembered install's.
    # an older file's single 'profile' is taken as its remembered install's only when it is inside that install: the
    # older launcher wrote a new --install next to the old profile, so the pair can't be trusted otherwise
    profiles = dict(c.get('profiles') or {})
    old = c.pop('profile', None)
    if old and c.get('install'):
        inside = os.path.commonpath([os.path.abspath(old), os.path.abspath(c['install'])]) == os.path.abspath(c['install'])
        if inside:
            profiles.setdefault(c['install'], old)
        else:
            print('totk-coop: the remembered profile %s is not in the remembered install %s: not used' % (old, c['install']))
    opt_profile = None
    for k, flag in (('install', '--install'), ('profile', '--profile'), ('port', '--port'),
                    ('python', '--python'), ('session', '--session'), ('player', '--player')):
        v = opt(a, flag)
        if k == 'profile':
            opt_profile = v
        if v:
            c[k] = os.path.abspath(v) if k in ('install', 'profile', 'session') else v
    opt(a, '--share')   # before TASK-109: the shared co-op save folder; ignored
    c.pop('share', None)
    character = opt(a, '--character')   # not remembered: the F1 row is where the choice lives
    game_args = shlex.split(opt(a, '--game-args', '') or '')
    new_game = '--new-game' in a
    if new_game:
        a.remove('--new-game')
    stop_on_stdin = '--stop-on-stdin' in a
    if stop_on_stdin:
        a.remove('--stop-on-stdin')
    mode = a[0]
    if mode not in ('host', 'join', 'status'):
        die('host, join or status (see --help)')
    if not c.get('install') or not os.path.isfile(os.path.join(c['install'], GAME_EXE)):
        die('give --install <your co-op install folder> once (the folder with %s and romfs)' % GAME_EXE)
    if not opt_profile:   # the profile remembered for this install, else its own default
        c['profile'] = profiles.get(c['install']) or os.path.join(c['install'], 'profile-coop')
        others = sorted({p for i, p in profiles.items() if i != c['install'] and p != c['profile']})
        if others:
            print('totk-coop: profile %s (this install\'s); remembered for other installs, not used: %s' % (c['profile'], ', '.join(others)))
    if new_game and not opt_profile:   # its own new profile; remembered below once it is made
        c['profile'] = os.path.join(c['install'], 'profile-coop-new')
    c.setdefault('port', '5578')
    c.setdefault('python', sys.executable)
    c.setdefault('session', os.path.join(HERE, 'coop_session.py'))
    if not new_game:
        profiles[c['install']] = c['profile']
    save_conf({**{k: v for k, v in c.items() if k != 'profile'}, 'profiles': profiles})
    if not os.path.isfile(c['session']):
        die('no coop_session.py at %s (give --session)' % c['session'])

    def session(*cmd, check=True):
        full = [c['python'], '-I', c['session'], *cmd]
        print('totk-coop: ' + ' '.join(cmd))
        r = subprocess.run(full)
        if check and r.returncode:
            die('coop_session.py %s failed (exit %d)' % (cmd[0], r.returncode))
        return r.returncode

    if mode == 'status':
        return session('status', '--profile', c['profile'], check=False)
    player = c.get('player')
    if not player:
        die('give --player <your name> once')
    host = mode == 'host'
    peer = a[1] if not host and len(a) > 1 else None
    if not host and not peer:
        die('join <host ip>')
    if new_game:
        if newest_slot(c['profile'])[1]:
            die('--new-game needs an empty profile, and %s has save slots (give --profile <a new folder>, or play it without '
                '--new-game)' % c['profile'])
        make_profile(c['install'], c['profile'])
        if session('newgame', '--player', player, '--profile', c['profile'], check=False):
            die('coop_session.py newgame failed (above): not starting the game')
        if not start_from_template(c['profile']):   # TASK-085: after the prologue
            die('no new-start save in %s: not starting the game' % NEW_START)
        stamp = time.strftime('%Y-%m-%d %H:%M:%S', time.gmtime())
        open(os.path.join(c['profile'], 'coop-profile.txt'), 'w').write('co-op profile for %s, made %s on %s (a new game)\n'
                                                                       % (player, stamp, platform.node()))
        profiles[c['install']] = c['profile']   # later sessions play this profile
        save_conf({**{k: v for k, v in c.items() if k != 'profile'}, 'profiles': profiles})
        print('totk-coop: a new game in %s, started after the prologue (the wake spot on the Great Sky Island): choose Continue '
              'at the title; this profile is now the one remembered for %s' % (c['profile'], c['install']))
    session('start' if host else 'join', '--player', player, '--profile', c['profile'])
    can_checkpoint = "'checkpoint'" in open(c['session']).read()   # the command (J-020); older tools lack it
    env = dict(os.environ, TOTK_COOP=('host:%s' % c['port']) if host else 'join:%s:%s' % (peer, c['port']),
               TOTK_COOP_PROGRESS='1', TOTK_COOP_NAME=player)
    if character:
        env['TOTK_COOP_CHARACTER'] = character
    print('totk-coop: starting the game (%s%s)' % (env['TOTK_COOP'], ', seen by the others as ' + character if character else ''))
    game = subprocess.Popen([os.path.join(c['install'], GAME_EXE), '--profile', c['profile'], *game_args],
                            cwd=c['install'], env=env)
    last = newest_slot(c['profile'])[0]
    stop = threading.Event()
    if stop_on_stdin:
        threading.Thread(target=stdin_stop, args=(stop,), daemon=True).start()
    asked = False
    try:
        while game.poll() is None:
            if stop.wait(5) and not asked:   # the launcher's Stop: close the game, then `end` below as after any session
                asked = True
                print('totk-coop: stopping: closing the game')
                close_game(game)
            m = newest_slot(c['profile'])[0]
            if m > last and time.time() - m > 3:   # the game has saved: back it up
                last = m
                if can_checkpoint:
                    session('checkpoint', '--player', player, '--profile', c['profile'], check=False)
    except KeyboardInterrupt:
        close_game(game)
        game.wait()
    print('totk-coop: the game ended (exit %s)' % game.returncode)
    return session('end', '--player', player, '--profile', c['profile'], check=False)


if __name__ == '__main__':
    sys.exit(main())
