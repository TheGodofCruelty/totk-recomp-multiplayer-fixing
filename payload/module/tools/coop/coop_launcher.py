#!/usr/bin/env python3
"""coop_launcher.py: since TASK-163 the co-op launcher is the TotK Recomp Launcher (the core's
tools/launcher/recomp_launcher.py, with this line's launcher_coop.py for Host/Join). This file only starts it, for older
starters and menu entries that name it."""
import runpy
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # -I leaves the script's folder out
import launcher_coop  # noqa: F401  (the co-op part; named here so tools/coop/setup_tools.py carries it into setups)

if __name__ == '__main__':
    sys.argv[0] = str(Path(__file__).resolve().parents[1] / 'launcher' / 'recomp_launcher.py')
    runpy.run_path(sys.argv[0], run_name='__main__')
