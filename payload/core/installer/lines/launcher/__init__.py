"""The TotK Recomp Launcher's part of the setup (TASK-163, Saito 2026-12-04). It belongs to the core (tools/lines/lines.py: no
line claims it), and is laid out like a code line's package (installer/lines/__init__.py) only so its step joins the step
order the way the lines' do, without changing upstream's step lists: the LauncherEntry step after FSR (steps.py here) and
its texts (text/).

The step makes the app-menu entry "TotK Recomp Launcher" (Linux; a Start-menu shortcut on Windows) for the setup's
launcher (tools/launcher/recomp_launcher.py: profiles, Solo, and Host/Join or Launch in VR when the install has them), and
replaces the co-op launcher's old entry for this setup. A setup without the launcher (upstream's) or an add-on install
(which has its own starters, tools/coop/addon) gets no entry.
"""

STEPS = (('launcher_entry', 'fsr'),)


def step_classes():
    from .steps import LauncherEntry
    return [LauncherEntry]
