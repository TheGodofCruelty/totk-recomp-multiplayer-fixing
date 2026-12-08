#!/usr/bin/env python3
"""The co-op's save work around a game session, all inside the player's own co-op profile (J-017; TASK-090: the save slots
are never written here; TASK-109: no shared co-op save folder any more).

Usage:
  coop_session.py start --player NAME --profile DIR       host, before the game: checks the profile has a co-op save
  coop_session.py join  --player NAME --profile DIR       guest, before the game: the same
  coop_session.py checkpoint --player NAME --profile DIR  while the game runs, after an autosave: a backup of the profile's
                        newest slot in <profile>/coop-backups/ (only when it changed since the last one)
  coop_session.py end   --player NAME --profile DIR       after the game: the same as checkpoint
  coop_session.py newgame --player NAME --profile DIR     before a --new-game: the profile's beaten list starts empty
  coop_session.py status --profile DIR
Exit codes: 0 done (or nothing to do), 1 any error. --host, --root and --romfs are accepted and not used (older launchers
pass them).

The rule (Saito 2026-11-29, TASK-090/091): a player's save is the one in their own co-op profile. Only --new-game puts a
save there (coop_play.py copies the post-prologue start, tools/coop/new-start/, into an empty profile); after that the game
alone writes its slots. What another player has done reaches a game live, through shared progress (runtime/coop_progress.c)
and the live beaten-enemy lines.

Saito, 2026-11-30 (TASK-109): **no shared co-op save.** Each local save keeps its own beaten list: <profile>/coop-beaten.txt
(placed enemies beaten until a Blood Moon, one placement hash in hex per line), which the runtime reads at start, appends
every kill it sees to (its own and the others'), and empties at a Blood Moon. Nothing copies a list into a profile or out
of it. Before this, start/join copied a world folder's beaten.txt (the old shared coop-save, or a launcher group's world
folder) into the profile: a clean save joined with the 11-29 play test's 63 kills, and the join replay carried them into the
host's fresh game. Slot backups: <profile>/coop-backups/<UTC time>-slot-NAME/ (progress.sav and side files), the newest
BACKUPS_KEEP; for putting a save back by hand, never read back.
"""
import datetime, hashlib, json, os, shutil, struct, sys

SIDE_FILES = ['direct_file_save_related.sav', 'footprint.sav', 'caption.sav']
MARKER = 'coop-profile.txt'                # <profile>/: made by --new-game; the runtime also pays the join snapshot's rewards there
SESSION_BEATEN = 'coop-beaten.txt'         # <profile>/: the save's own beaten list: the runtime reads it at start, appends each new one, empties it at a Blood Moon
BACKUPS = 'coop-backups'                   # <profile>/: slot backups
BACKUPS_KEEP = 10                          # slot backups kept per player


def opt(a, k, default=None):
    return a[a.index(k) + 1] if k in a else default


def now():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%d-%H%M%S')


def save_user_dir(profile):
    """<profile>/save/<uid hex>: the runtime names the save folder after <profile>/account.uid (16 bytes: lo, hi
    little-endian; folder = hi then lo as 16 hex digits each). None without an account.uid."""
    up = os.path.join(profile, 'account.uid')
    if not os.path.exists(up): return None
    b = open(up, 'rb').read()
    if len(b) != 16: sys.exit(f'{up}: not a 16-byte account identity')
    lo, hi = struct.unpack('<QQ', b)
    return os.path.join(profile, 'save', f'{hi:016x}{lo:016x}')


def newest_slot(profile):
    """The slot folder with the newest progress.sav, or None."""
    u = save_user_dir(profile)
    if u is None or not os.path.isdir(u): return None
    s = [os.path.join(u, d) for d in os.listdir(u)
         if d.startswith('slot_') and os.path.exists(os.path.join(u, d, 'progress.sav'))]
    return max(s, key=lambda d: os.path.getmtime(os.path.join(d, 'progress.sav'))) if s else None


def read_keys(fp):
    """The hex keys of a beaten list (a profile's; '#' lines, such as an older launcher's id line, skipped)."""
    if not os.path.exists(fp): return []
    return [l for l in (l.strip() for l in open(fp)) if l and not l.startswith('#')]


def write_keys(fp, keys):
    tmp = fp + '.tmp'
    open(tmp, 'w').write(''.join(k + '\n' for k in keys))
    os.replace(tmp, fp)


def check_profile(profile):
    """start/join: the profile must be a co-op profile with a save (made by --new-game)."""
    if not os.path.exists(os.path.join(profile, MARKER)) or not newest_slot(profile):
        sys.exit(f'{profile} has no co-op save: start one with --new-game (it begins after the prologue, and the others\' '
                 f'progress reaches it once you play together)')


def before_game(player, profile, host):
    """start/join: the profile's own save and its own beaten list are played as they are (nothing is copied in)."""
    check_profile(profile)
    n = len(read_keys(os.path.join(profile, SESSION_BEATEN)))
    print(f'{"host" if host else "guest"} {player}: {os.path.basename(newest_slot(profile))} of {profile} is played as it is; '
          f'{n} beaten placed enemies in its own list (until a Blood Moon)')


def new_game(player, profile):
    """Before a --new-game: the profile's beaten list starts empty (a new save has beaten nothing)."""
    os.makedirs(profile, exist_ok=True)
    write_keys(os.path.join(profile, SESSION_BEATEN), [])
    print(f'new game: {profile} starts with nothing beaten')


def slot_digest(sd):
    h = hashlib.sha256()
    for f in ['progress.sav'] + SIDE_FILES:
        fp = os.path.join(sd, f)
        if os.path.exists(fp): h.update(open(fp, 'rb').read())
    return h.hexdigest()


def prune_backups(profile, player):
    bd = os.path.join(profile, BACKUPS)
    mine = sorted(d for d in os.listdir(bd) if d.endswith(f'-slot-{player}') and os.path.isdir(os.path.join(bd, d)))
    for d in mine[:-BACKUPS_KEEP]:
        shutil.rmtree(os.path.join(bd, d), ignore_errors=True)


def after_save(player, profile):
    """checkpoint/end: a backup of the profile's newest slot in the profile's own coop-backups/ (when it changed)."""
    sd = newest_slot(profile)
    if not sd:
        print(f'{player}: no save in {profile} yet: nothing to back up')
        return
    state = os.path.join(profile, f'coop-checkpoint-{player}.json')
    dig = slot_digest(sd)
    st = json.load(open(state)) if os.path.exists(state) else {}
    if st.get('slot') == sd and st.get('digest') == dig:
        print(f'{player}: newest slot unchanged since the last backup ({os.path.basename(sd)})')
        return
    dst = os.path.join(profile, BACKUPS, f'{now()}-slot-{player}')
    os.makedirs(dst, exist_ok=True)
    for f in ['progress.sav'] + SIDE_FILES:
        if os.path.exists(os.path.join(sd, f)): shutil.copy2(os.path.join(sd, f), os.path.join(dst, f))
    prune_backups(profile, player)
    json.dump({'slot': sd, 'digest': dig, 'time': now()}, open(state, 'w'))
    print(f'{player}: {os.path.basename(sd)} backed up to {dst}')


def main():
    a = sys.argv[1:]
    if not a: sys.exit(__doc__)
    cmd, player, profile = a[0], opt(a, '--player'), opt(a, '--profile')
    if cmd == 'status':
        if not profile: sys.exit('status needs --profile')
        print('beaten placed enemies:', len(read_keys(os.path.join(profile, SESSION_BEATEN))))
        bd = os.path.join(profile, BACKUPS)
        print('slot backups:', len(os.listdir(bd)) if os.path.isdir(bd) else 0)
        return
    if cmd not in ('start', 'join', 'checkpoint', 'end', 'newgame'): sys.exit(__doc__)
    if not player or not profile: sys.exit(f'{cmd} needs --player and --profile')
    if cmd in ('start', 'join'):
        before_game(player, profile, cmd == 'start')
    elif cmd == 'newgame':
        new_game(player, profile)
    else:
        after_save(player, profile)


if __name__ == '__main__':
    main()
