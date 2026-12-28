"""The installation log: what is needed to find a fault on a Mac that we cannot look at.

install.py writes it to stderr, which the app (main.m) adds to install.log. Players may put that file on the internet, so
their home folder is only ~ in it, and nothing goes in that belongs to an account, or is the game's code.
"""
import contextlib
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
import time


def log(*what):
    print(*what, file=sys.stderr, flush=True)


class Journal:
    """Takes the place of sys.stderr, so that Python's own words about a fault go through it as well."""
    def __init__(self, to):
        self.to, self.rest, self.home = to, '', str(Path.home())

    def write(self, text):
        *lines, self.rest = (self.rest + text).split('\n')
        with contextlib.suppress(OSError):      # the disk is full, say: that is for the player to hear, not a reason to stop
            for line in lines:
                self.to.write(f'{time.strftime("%H:%M:%S")}  {line.replace(self.home, "~")}\n')
        self.flush()
        return len(text)

    def flush(self):
        with contextlib.suppress(OSError):
            self.to.flush()


def ask(*command):
    """What a program says. The log is never a reason to stop."""
    try:
        p = subprocess.run(list(map(str, command)), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=20)
        return p.stdout.strip() or f'(nothing, exit {p.returncode})'
    except (OSError, subprocess.SubprocessError) as e:
        return f'({type(e).__name__}: {e})'


def run(*command):
    """Whether a program did its work. What it says goes in the log through the Journal: written by the program itself,
    the player's name would stay in it."""
    p = subprocess.run(list(map(str, command)), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    said = p.stdout.splitlines()
    for line in said[:20] + ([f'and {len(said) - 20} more lines'] if len(said) > 20 else []):
        log('     ', line)
    return p.returncode == 0


def disk(folder):
    """Free space, and what kind of disk it is: another one than the Mac's own may be slow, or know no links."""
    folder = next(p for p in (folder, *folder.parents) if p.exists())
    device = ask('/bin/df', '-k', folder).splitlines()[-1].split()[0]
    about = dict(re.findall(r'^ *(File System Personality|Protocol|Device Location|Volume Read-Only): +(.*)$', ask('/usr/sbin/diskutil', 'info', device), re.M))
    return f'{shutil.disk_usage(folder).free / 1e9:.1f} GB free; ' + ', '.join(f'{k}: {v}' for k, v in about.items())


def memory():
    return f"swap {ask('/usr/sbin/sysctl', '-n', 'vm.swapusage')}; pressure {ask('/usr/sbin/sysctl', '-n', 'kern.memorystatus_vm_pressure_level')} (1: none, 2: some, 4: much)"


def mac():
    chip, model, cores, size = (ask('/usr/sbin/sysctl', '-n', x) for x in ('machdep.cpu.brand_string', 'hw.model', 'hw.ncpu', 'hw.memsize'))
    log(f"Mac: {chip}, {model}, {cores} cores, {int(size) >> 30 if size.isdigit() else size} GB; macOS {platform.mac_ver()[0]} ({ask('/usr/bin/sw_vers', '-buildVersion')}); {platform.machine()}")
    log('memory:', memory())
    log('power:', ask('/usr/bin/pmset', '-g', 'batt').splitlines()[0])
