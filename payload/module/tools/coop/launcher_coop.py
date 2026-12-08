#!/usr/bin/env python3
"""launcher_coop.py: the co-op line's part of the TotK Recomp Launcher (TASK-163; the window is the core's
tools/launcher/recomp_launcher.py, which loads this file when the setup has it and offers Host/Join only then).

  CHARACTERS, CHAR_LABEL, CHAR_ID   the co-op characters (TOTK_COOP_CHARACTER, coop_play.py --character)
  command(...)                      the coop_play.py command line of a Host or Join session
  local_addresses()                 this PC's addresses a friend types to join
  is_coop_profile(profile)          whether a profile is a co-op one (coop-profile.txt, made by --new-game)
  char_pictures                     the characters' pictures from the install's own romfs (char_pictures.py)
"""
import ipaddress, re, subprocess, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
COOP_PLAY = HERE / 'coop_play.py'
sys.path.insert(0, str(HERE))
import char_pictures  # noqa: E402,F401  (the characters' pictures, from the install's own romfs, cached)

# coop_character values (runtime/coop_player.c char_valid, tools/char_model.py CHARS); '' = the game's F1 row decides
CHARACTERS = [('link', 'Link'), ('zelda', 'Zelda'), ('zelda_dress', 'Zelda (Hyrule dress)'), ('tulin', 'Tulin'),
              ('riju', 'Riju'), ('purah', 'Purah'), ('teba', 'Teba'), ('yona', 'Yona'), ('mineru', 'Mineru'),
              ('', 'Game setting (F1 row)')]
CHAR_LABEL = dict(CHARACTERS)
CHAR_ID = {v: k for k, v in CHARACTERS}
MARKER = 'coop-profile.txt'   # coop_session.py MARKER: a co-op profile (start/join refuse a profile without it)


def is_coop_profile(profile):
    return (Path(profile) / MARKER).is_file()


def command(c, g, host, peer, game_args='', new=False):
    """The coop_play.py command line for a Host (host) or Join (peer) session of profile g. game_args: the launcher's game
    arguments (with --vr when ticked); new: the profile has no save yet (--new-game, the post-prologue start, TASK-090)."""
    cmd = [sys.executable, '-u', '-I', str(COOP_PLAY), 'host' if host else 'join']
    if not host:
        cmd.append(peer)
    cmd += ['--player', c['player'], '--install', c['install'], '--profile', g['profile'],
            '--port', str(c['port']),
            # always this setup's own session tool and Python: coop_play.py otherwise takes the ones remembered in
            # ~/.config/totk-coop.json, which can be an older setup's (its coop_session.py from before TASK-090: "run init")
            '--session', str(HERE / 'coop_session.py'), '--python', sys.executable]
    if g.get('character'):
        cmd += ['--character', g['character']]
    if new:
        cmd.append('--new-game')
    if game_args:
        cmd += ['--game-args', game_args]
    return cmd


def local_addresses():
    """[(address, kind)] of this PC's IPv4 addresses, the ones a friend types to join (Tailscale first)."""
    found = []
    try:
        out = subprocess.run(['ip', '-4', '-o', 'addr', 'show'], capture_output=True, text=True, timeout=3).stdout
        found = re.findall(r'inet (\d+\.\d+\.\d+\.\d+)/', out)
    except (OSError, subprocess.SubprocessError):
        import socket
        try:
            found = [i[4][0] for i in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)]
        except OSError:
            pass
    res = []
    for a in dict.fromkeys(found):
        ip = ipaddress.ip_address(a)
        if ip.is_loopback or ip.is_link_local:
            continue
        kind = ('Tailscale' if ip in ipaddress.ip_network('100.64.0.0/10') else
                'Radmin' if ip in ipaddress.ip_network('26.0.0.0/8') else
                'ZeroTier' if ip in ipaddress.ip_network('10.147.0.0/16') else
                'LAN' if ip.is_private else 'Internet')
        res.append((a, kind))
    order = ['Tailscale', 'ZeroTier', 'Radmin', 'LAN', 'Internet']
    return sorted(res, key=lambda r: order.index(r[1]))
