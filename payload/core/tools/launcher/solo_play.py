#!/usr/bin/env python3
"""solo_play.py: the TotK Recomp Launcher's Solo mode (TASK-163, Saito 2026-12-04): the game exactly as without co-op.

  solo_play.py --install DIR --profile DIR [--player NAME] [--game-args "..."] [--stop-on-stdin]

Starts <install>/totk --profile <profile> <game args> in the install folder with every TOTK_COOP* variable taken out of the
environment, so no co-op code runs (runtime/coop.c start_thread returns at once without TOTK_COOP; the beaten list
coop-beaten.txt and the rewards ledger are neither read nor written). Saito: "solo should boot up like the game has no coop".
A profile folder without a save gets the game's own new game (the game makes account.uid and its save folder itself).

Around the game only the slot backups, as in co-op: each time the game writes a save slot, and once more after it ends, the
newest slot is copied to <profile>/coop-backups/<UTC time>-slot-<player>/ (the newest BACKUPS_KEEP; the same names, files
and state file <profile>/coop-checkpoint-<player>.json as tools/coop/coop_session.py after_save, so a profile has one
backup history whatever mode it was played in). For putting a save back by hand; never read back.

Stop: Ctrl+C (the launcher's Stop on Linux) or, with --stop-on-stdin (Windows), a line "stop" on stdin closes the game the
way it handles itself (Linux SIGINT, Windows WM_CLOSE), then the last backup is made. Standard library only (core line: a
setup without co-op has it too).
"""
import datetime, hashlib, json, os, shlex, shutil, signal, struct, subprocess, sys, threading, time

WIN = os.name == 'nt'
GAME_EXE = 'totk.exe' if WIN else 'totk'
# as tools/coop/coop_session.py (SIDE_FILES, BACKUPS, BACKUPS_KEEP, after_save): keep them the same
SIDE_FILES = ['direct_file_save_related.sav', 'footprint.sav', 'caption.sav']
BACKUPS = 'coop-backups'
BACKUPS_KEEP = 10
SETTLE_S = 3      # a slot is backed up once its progress.sav is this many seconds old (the game has finished writing it)
POLL_S = 5


def opt(args, name, default=None):
    if name in args:
        i = args.index(name)
        v = args[i + 1]
        del args[i:i + 2]
        return v
    return default


def die(msg, code=1):
    print('totk-solo: ' + msg, file=sys.stderr)
    sys.exit(code)


def solo_env(base=None):
    """The game's environment: base (this one) without any TOTK_COOP* variable."""
    return {k: v for k, v in (os.environ if base is None else base).items() if not k.startswith('TOTK_COOP')}


def now():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d-%H%M%S')


def newest_slot(profile):
    """The slot folder with the newest progress.sav under <profile>/save/<uid hex>/, or None."""
    try:
        lo, hi = struct.unpack('<QQ', open(os.path.join(profile, 'account.uid'), 'rb').read(16))
    except (OSError, struct.error):
        return None
    u = os.path.join(profile, 'save', f'{hi:016x}{lo:016x}')
    try:
        s = [os.path.join(u, d) for d in os.listdir(u)
             if d.startswith('slot_') and os.path.isfile(os.path.join(u, d, 'progress.sav'))]
    except OSError:
        return None
    return max(s, key=lambda d: os.path.getmtime(os.path.join(d, 'progress.sav'))) if s else None


def slot_mtime(profile):
    sd = newest_slot(profile)
    return os.path.getmtime(os.path.join(sd, 'progress.sav')) if sd else 0


def slot_digest(sd):
    h = hashlib.sha256()
    for f in ['progress.sav'] + SIDE_FILES:
        fp = os.path.join(sd, f)
        if os.path.exists(fp):
            h.update(open(fp, 'rb').read())
    return h.hexdigest()


def back_up(profile, player):
    """The newest slot to <profile>/coop-backups/ when it changed since the last backup (coop_session.py after_save)."""
    sd = newest_slot(profile)
    if not sd:
        print(f'totk-solo: no save in {profile} yet: nothing to back up')
        return None
    state = os.path.join(profile, f'coop-checkpoint-{player}.json')
    dig = slot_digest(sd)
    try:
        st = json.load(open(state))
    except (OSError, ValueError):
        st = {}
    if st.get('slot') == sd and st.get('digest') == dig:
        print(f'totk-solo: newest slot unchanged since the last backup ({os.path.basename(sd)})')
        return None
    dst = os.path.join(profile, BACKUPS, f'{now()}-slot-{player}')
    os.makedirs(dst, exist_ok=True)
    for f in ['progress.sav'] + SIDE_FILES:
        if os.path.exists(os.path.join(sd, f)):
            shutil.copy2(os.path.join(sd, f), os.path.join(dst, f))
    bd = os.path.join(profile, BACKUPS)
    mine = sorted(d for d in os.listdir(bd) if d.endswith(f'-slot-{player}') and os.path.isdir(os.path.join(bd, d)))
    for d in mine[:-BACKUPS_KEEP]:
        shutil.rmtree(os.path.join(bd, d), ignore_errors=True)
    json.dump({'slot': sd, 'digest': dig, 'time': now()}, open(state, 'w'))
    print(f'totk-solo: {os.path.basename(sd)} backed up to {dst}')
    return dst


def close_game(game):
    """Ask the game to quit the way it handles itself (coop_play.py close_game): Linux SIGINT; Windows WM_CLOSE to its
    windows (no SIGINT for another process there; WM_CLOSE is the game's own close path)."""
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
    """--stop-on-stdin: a line "stop" on stdin, or stdin closing (the launcher ended), sets stop."""
    try:
        for line in sys.stdin:
            if line.strip() == 'stop':
                break
    except (OSError, ValueError):
        pass
    stop.set()


def main(argv=None):
    a = sys.argv[1:] if argv is None else list(argv)
    if not a or a[0] in ('-h', '--help'):
        print(__doc__)
        return 0
    install, profile = opt(a, '--install'), opt(a, '--profile')
    player = (opt(a, '--player') or 'player').strip() or 'player'
    game_args = shlex.split(opt(a, '--game-args', '') or '')
    stop_on_stdin = '--stop-on-stdin' in a
    if stop_on_stdin:
        a.remove('--stop-on-stdin')
    if a:
        die('unknown arguments: ' + ' '.join(a))
    if not install or not os.path.isfile(os.path.join(install, GAME_EXE)):
        die(f'give --install <your TotK Recomp install folder> (the folder with {GAME_EXE} and romfs)')
    if not profile:
        die('give --profile <the profile folder>')
    install, profile = os.path.abspath(install), os.path.abspath(profile)
    os.makedirs(profile, exist_ok=True)
    cmd = [os.path.join(install, GAME_EXE), '--profile', profile, *game_args]
    print('totk-solo: starting the game without co-op: ' + shlex.join(cmd))
    game = subprocess.Popen(cmd, cwd=install, env=solo_env())
    last = slot_mtime(profile)
    stop = threading.Event()
    if stop_on_stdin:
        threading.Thread(target=stdin_stop, args=(stop,), daemon=True).start()
    asked = False
    try:
        while game.poll() is None:
            if stop.wait(POLL_S) and not asked:   # the launcher's Stop: close the game, then the last backup below
                asked = True
                print('totk-solo: stopping: closing the game')
                close_game(game)
            m = slot_mtime(profile)
            if m > last and time.time() - m > SETTLE_S:   # the game has saved: back it up
                last = m
                back_up(profile, player)
    except KeyboardInterrupt:
        close_game(game)
        game.wait()
    print(f'totk-solo: the game ended (exit {game.returncode})')
    back_up(profile, player)
    return 0


if __name__ == '__main__':
    sys.exit(main())
