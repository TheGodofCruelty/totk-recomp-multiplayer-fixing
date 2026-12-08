"""The TotK Recomp Launcher's install step (TASK-163; installer/lines/launcher/__init__.py)."""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

from ...runner import Step
from ...steps import fingerprint, remove

NAME = 'TotK Recomp Launcher'
COMMENT = 'Play TotK Recomp: solo, co-op or VR, with your profiles'
DESKTOP = 'totk-recomp-launcher.desktop'     # the app-menu entry (Linux, XDG applications folder)
ICON = 'totk-launcher.ico'                   # the entry's icon, copied into the install (the VR step owns totk.ico)
STARTER = 'totk-recomp-launcher'             # the setup's starter script (tools/launcher/, copied to the setup's top)
OLD_STARTER = 'totk-coop-launcher'           # the co-op launcher's starter: entries running this setup's copy are replaced
# A PowerShell script for the Windows shortcut (WScript.Shell); the paths come in the environment, never quoted into it
LNK_PS = (
    "$ErrorActionPreference = 'Stop'; $sh = New-Object -ComObject WScript.Shell; "
    "$p = Join-Path ([Environment]::GetFolderPath('Programs')) ($env:TOTK_NAME + '.lnk'); $s = $sh.CreateShortcut($p);"
    " $s.TargetPath = $env:TOTK_PY; $s.Arguments = '-I \"' + $env:TOTK_SCRIPT + '\"'; $s.WorkingDirectory = $env:TOTK_SETUP;"
    " $s.IconLocation = $env:TOTK_EXE + ',0'; $s.Description = $env:TOTK_COMMENT; $s.Save(); Write-Output $p")


def apps_dir():
    return Path(os.environ.get('XDG_DATA_HOME') or Path.home() / '.local' / 'share') / 'applications'


def desktop_exec_quote(path):
    """A path as one argument of a .desktop Exec line (the Desktop Entry spec's quoting)."""
    return '"' + re.sub(r'(["`$\\])', r'\\\1', str(path)) + '"'


def exec_paths(text):
    """The paths in a .desktop file's Exec lines (quoted or not), unquoted."""
    out = []
    for line in text.splitlines():
        if line.startswith('Exec='):
            for q, bare in re.findall(r'"((?:[^"\\]|\\.)*)"|(\S+)', line[5:]):
                out.append(re.sub(r'\\(.)', r'\1', q) if q else bare)
    return out


def old_entries(setup, apps):
    """App-menu entries that start this setup's co-op launcher (<setup>/totk-coop-launcher): the old "TotK Co-op" entry,
    replaced by the launcher's. Entries of other setups are left alone."""
    want = (Path(setup) / OLD_STARTER).resolve()
    found = []
    try:
        files = sorted(apps.glob('*.desktop'))
    except OSError:
        return found
    for f in files:
        if f.name == DESKTOP:
            continue
        try:
            paths = exec_paths(f.read_text(encoding='utf-8', errors='replace'))
        except OSError:
            continue
        if any(Path(p).name == OLD_STARTER and Path(p).resolve() == want for p in paths):
            found.append(f)
    return found


class LauncherEntry(Step):
    """The app-menu entry "TotK Recomp Launcher" for this setup's launcher (see __init__.py). Nothing here stops the install:
    a failure warns in the log, and the next run tries again."""

    id = 'launcher_entry'

    def script(self, ctx):
        return ctx.layout.tools / 'launcher' / 'recomp_launcher.py'

    def wanted(self, ctx):
        """None when the entry is wanted, else why not."""
        if not self.script(ctx).is_file():
            return 'no launcher in this setup'
        if (ctx.dest / 'addons' / 'modules.json').is_file():
            return 'an add-on install: its own starters'
        return None

    def key(self, ctx):
        why = self.wanted(ctx)
        return fingerprint('launcher-entry-1', why or 'on', str(ctx.layout.root), str(ctx.dest))

    def current(self, ctx, record):
        if record.get('failed'):
            return False
        return all(Path(p).is_file() for p in record.get('entries', []))

    def run(self, ctx):
        rep = ctx.reporter
        old = ctx.state.get('steps', {}).get(self.id, {})
        why = self.wanted(ctx)
        if why:
            for p in old.get('entries', []):   # an earlier run's entry goes (the launcher removed, now an add-on install)
                remove(Path(p))
            rep.log(f'launcher: no app-menu entry ({why})')
            return {'skipped': why}
        try:
            entries = self.windows(ctx) if os.name == 'nt' else self.linux(ctx)
        except (OSError, subprocess.SubprocessError) as e:
            rep.log(f'launcher: the app-menu entry failed ({str(e)[:300]}); start {self.script(ctx)} with the setup\'s Python')
            return {'failed': True}
        rep.log('launcher: ' + ', '.join(entries))
        return {'entries': entries}

    def python(self, ctx):
        return Path(sys.executable) if ctx.layout.dev else ctx.layout.python

    def linux(self, ctx):
        layout, dest, apps = ctx.layout, ctx.dest, apps_dir()
        starter = layout.root / STARTER
        run = desktop_exec_quote(starter) if starter.is_file() else \
            f'{desktop_exec_quote(self.python(ctx))} -I {desktop_exec_quote(self.script(ctx))}'
        icon = layout.runtime / 'totk.ico'
        if icon.is_file():
            shutil.copyfile(icon, dest / ICON)
        text = (f'[Desktop Entry]\nType=Application\nName={NAME}\nComment={COMMENT}\nExec={run}\nPath={layout.root}\n'
                'Terminal=false\nCategories=Game;\n' + (f'Icon={dest / ICON}\n' if icon.is_file() else ''))
        apps.mkdir(parents=True, exist_ok=True)
        for f in old_entries(layout.root, apps):
            remove(f)
            ctx.reporter.log(f'launcher: the co-op launcher\'s old entry {f} replaced')
        path = apps / DESKTOP
        tmp = path.with_name(path.name + '.tmp')
        tmp.write_text(text, encoding='utf-8')
        tmp.chmod(0o755)   # trusted by file managers that ask before running a .desktop file
        os.replace(tmp, path)
        return [str(path)]

    def windows(self, ctx):
        py = self.python(ctx)
        if py.with_name('pythonw.exe').is_file():
            py = py.with_name('pythonw.exe')   # no console window
        env = dict(os.environ, TOTK_NAME=NAME, TOTK_COMMENT=COMMENT, TOTK_PY=str(py), TOTK_SCRIPT=str(self.script(ctx)),
                   TOTK_SETUP=str(ctx.layout.root), TOTK_EXE=str(ctx.dest / 'totk.exe'))
        r = subprocess.run(['powershell', '-NoProfile', '-NonInteractive', '-Command', LNK_PS], env=env,
                           capture_output=True, text=True, timeout=60,
                           creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        if r.returncode:
            raise OSError(f'PowerShell {r.returncode}: {(r.stderr or r.stdout).strip()[:250]}')
        return [line.strip() for line in r.stdout.splitlines() if line.strip()]
