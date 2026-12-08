"""The VR line's part of the setup (TASK-152, installer/lines/__init__.py): the --vr option and the window's "Set up VR"
box, the Vr step after FSR (steps.py here), VR's square HUD layout and each headset's for the Shapes step, and its texts
(text/).

--vr sets the install up for VR (docs/vr.md): a "TotK VR" shortcut that starts the game with --vr, the square HUD layouts
VR draws with and, on Windows, Khronos's OpenXR loader (openxr_loader.dll) from the OpenXR SDK's release (steps.py, Vr).
"""
import os
import re
from pathlib import Path

# A setup built without VR (TASK-150: the public multiplayer add-on deletes runtime/vr_camera.c, tools/coop/addon/public.py)
# offers no VR: no Set up VR box, no --vr, no Vr step.
VR_BUILT = (Path(__file__).resolve().parents[3] / 'runtime' / 'vr_camera.c').is_file()
# the square picture VR draws each eye at (main.c vr_setup), after the other shapes of runtime/cfg.c SHAPED
VR_SIZE = '2048x2048'
ASPECT_SIZES = (VR_SIZE,)
# The "TotK VR" shortcut the setup puts in the install folder (steps.py Vr): its presence means the install is set up
# for VR, so later runs keep the VR layouts and the window ticks Set up VR again.
VR_SHORTCUT = 'TotK VR.lnk' if os.name == 'nt' else 'TotK VR.desktop'


# The game notes each headset's view in this file next to totk.ini (runtime/vk_xr.c vh_note): name TAB tangents TAB the
# folder size of its HUD layout (runtime/cfg.c cfg_shape_size: any VR shape has one, at 2048 high).
VR_HEADSETS = 'vr-headset.txt'


def vr_layouts(dest):
    """The HUD layout sizes of the headsets the game has played with in VR (vr-headset.txt), e.g. ['2112x2048']."""
    try:
        text = (Path(dest) / VR_HEADSETS).read_text(encoding='utf-8', errors='replace')
    except OSError:
        return []
    out = []
    for line in text.splitlines():
        cols = line.split('\t')
        if line.startswith('#') or len(cols) < 3:
            continue
        m = re.fullmatch(r'(\d+)x(\d+)', cols[2].strip())
        if m and 256 <= int(m.group(1)) <= 8192 and 256 <= int(m.group(2)) <= 8192:
            out.append(f'{int(m.group(1))}x{int(m.group(2))}')
    return out


def vr_set_up(dest):
    try:
        return (Path(dest) / VR_SHORTCUT).is_file()
    except (OSError, ValueError):
        return False


def shape_sizes(dest, options):
    """VR's square shape plus each headset's own (vr-headset.txt) when VR is set up (--vr, or the install's VR shortcut)."""
    if getattr(options, 'vr', False) or vr_set_up(dest):
        return [VR_SIZE] + vr_layouts(dest)
    return []


STEPS = (('vr', 'fsr'),)
SELFTEST_STEPS = ('vr',)


def step_classes():
    from .steps import Vr
    return [Vr]


def add_arguments(ap):
    ap.add_argument('--vr', action='store_true', help='set up VR (SteamVR headsets): a "TotK VR" shortcut that starts '
                                                    "the game with --vr; on Windows also Khronos's OpenXR loader "
                                                    '(Apache-2.0) next to the game')


def check_arguments(ap, args):
    if args.vr and not VR_BUILT:
        ap.error('--vr: this setup is built without VR')


# Off by default; ticked again for an install already set up for VR (gui.py refresh_form, vr_set_up)
GUI_OPTIONS = ({'name': 'vr', 'text': 'ui.vr', 'help': 'ui.vr_help', 'set_up': vr_set_up},) if VR_BUILT else ()
