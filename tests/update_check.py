#!/usr/bin/env python3
"""Checks an update on Windows: the installer over an earlier version, while Meok runs and after it was closed.

    python tests/update_check.py --setup Meok-Setup-NEW.exe --programs FOLDER [--old Meok-Setup-OLD.exe] [--runner CMD --local FOLDER]

FOLDER of --programs holds the Meok.exe and the meok-cli.exe that the new installer carries. Without --old the new installer is also the earlier version. For a test machine: it installs and
removes Meok for the current user, and refuses to start where Meok is already there. --runner and --local (the folder that stands for %LOCALAPPDATA%): for Wine on Linux.
Standard library only. Exit status 0: every check passed."""
import argparse
import hashlib
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
from pathlib import Path

UNINST = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Meok"
CONTEXT = r"Software\Classes\SystemFileAssociations\.pdf\shell\MeokEdit"
NAMES = ("Meok.exe", "meok-cli.exe")
IN_USE = 3
RUNS_S = 25
bad, runner = [], []


def check(name, ok, detail=""):
    print("%-6s %s%s" % ("ok" if ok else "FAILED", name, "" if ok or detail == "" else ": " + str(detail)), flush=True)
    if not ok:
        bad.append(name)


def run(*args, timeout=180):
    return subprocess.run([*runner, *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=timeout)


def reg(key, value=None):
    """A value of HKEY_CURRENT_USER (without `value`: whether the key is there)."""
    r = run("reg", "query", "HKCU\\" + key, *(["/v", value] if value else []))
    if value is None:
        return r.returncode == 0
    m = re.search(r"REG_\w+\s+(.*?)\s*$", r.stdout.decode("utf-8", "replace"), re.M)
    return m.group(1) if r.returncode == 0 and m else None


def wait_until(what, seconds=60):
    end = time.monotonic() + seconds
    while not what() and time.monotonic() < end:
        time.sleep(0.5)
    return what()


def main():
    ap = argparse.ArgumentParser(description="update check of the Meok installer")
    ap.add_argument("--setup", required=True, type=Path)
    ap.add_argument("--old", type=Path)
    ap.add_argument("--programs", required=True, type=Path)
    ap.add_argument("--runner", default="")
    ap.add_argument("--local", type=Path)
    a = ap.parse_args()
    runner[:] = shlex.split(a.runner)
    if sys.platform != "win32" and not (runner and a.local):
        print("this check needs Windows, or --runner and --local")
        return 2
    inst = (a.local or Path(os.environ["LOCALAPPDATA"])) / "Programs" / "Meok"
    if inst.exists() or reg(UNINST):
        print("Meok is already on this computer; nothing was done")
        return 2
    setup, old = a.setup.resolve(), (a.old or a.setup).resolve()

    def version_of(p):
        return re.fullmatch(r"Meok-Setup-(.+)\.exe", p.name).group(1)

    def programs(folder):
        return [hashlib.sha256((folder / n).read_bytes()).hexdigest() if (folder / n).is_file() else None for n in NAMES]

    def state():
        return programs(inst) + [(inst / "uninstall.exe").is_file(), reg(UNINST, "DisplayVersion")]

    check("install %s" % version_of(old), run(old, "/S").returncode == 0)
    check("  the right-click entry is there", reg(CONTEXT))
    run("reg", "delete", "HKCU\\" + CONTEXT, "/f")                       # what a user has who took the tick away
    before = state()
    check("  it is installed", None not in before[:2] and before[2:] == [True, version_of(old)], before)

    with tempfile.TemporaryDirectory(prefix="meok-update-", dir=a.local, ignore_cleanup_errors=True) as tmp:
        tmp = Path(tmp)
        (tmp / "prof").mkdir()
        (tmp / "hold.txt").write_text("sleep %d\nquit\n" % (RUNS_S * 1000), "ascii")
        if runner:
            for p in (tmp, tmp / "prof", tmp / "hold.txt"):
                p.chmod(0o777)
        began = time.monotonic()
        meok = subprocess.Popen([*runner, str(inst / "Meok.exe"), "--selftest-ui", "hold.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"], cwd=tmp,
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            time.sleep(4)
            check("Meok runs", meok.poll() is None, meok.poll())
            r = run(setup, "/S")
            check("the installer ends with exit code %d while Meok runs" % IN_USE, r.returncode == IN_USE, r.returncode)
            check("  nothing was changed", state() == before, state())
            if not a.old:
                r = run(inst / "uninstall.exe", "/S", "_?=" + str(inst) if not runner else "_?=Z:" + str(inst).replace("/", "\\"))
                check("the uninstaller ends with exit code %d while Meok runs" % IN_USE, r.returncode == IN_USE, r.returncode)
                check("  nothing was changed", state() == before, state())
            check("Meok still runs", meok.poll() is None and time.monotonic() - began < RUNS_S, "after %.0f s" % (time.monotonic() - began))
        finally:
            code = meok.wait(timeout=120)
        check("Meok ended by itself", code == 0, code)

    r = run(setup, "/S")
    check("update to %s" % version_of(setup), r.returncode == 0, r.returncode)
    check("  the new programs are there", programs(inst) == programs(a.programs), programs(inst))
    check("  Windows lists the new version", reg(UNINST, "DisplayVersion") == version_of(setup), reg(UNINST, "DisplayVersion"))
    check("  Windows lists a publisher and a silent uninstall", bool(reg(UNINST, "Publisher")) and (reg(UNINST, "QuietUninstallString") or "").endswith("/S"))
    check("  the right-click entry that the user had declined stays away", not reg(CONTEXT))

    def uninstall(what):
        run(inst / "uninstall.exe", "/S")                                    # it goes on in a copy of itself, so wait for the folder
        check(what, wait_until(lambda: not inst.exists() and not reg(UNINST)), [p.name for p in inst.glob("*")])
        check("  the right-click entry is gone", not reg(CONTEXT))

    uninstall("uninstall")
    check("install where there was none", run(setup, "/S").returncode == 0)
    check("  the right-click entry is there", reg(CONTEXT))
    uninstall("uninstall again")
    print("every check passed" if not bad else "%d checks FAILED" % len(bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
