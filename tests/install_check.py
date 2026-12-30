#!/usr/bin/env python3
"""Checks the files of a release on Windows: checksums, install, install over itself, uninstall, and that the user's own files stay.

    python tests/install_check.py --dir FOLDER

FOLDER holds Meok-Setup-<ver>.exe, Meok-portable-<ver>.zip, Meok-source-<ver>.zip and SHA256SUMS. For a test machine: it installs and removes Meok for the current user, and
refuses to start where Meok or its data folder is already there. Standard library only. Exit status 0: every check passed."""
import argparse
import hashlib
import os
import re
import subprocess
import sys
import time
import zipfile
from pathlib import Path

UNINST = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Meok"
KEYS = [UNINST, r"Software\Microsoft\Windows\CurrentVersion\App Paths\Meok.exe", r"Software\Classes\Applications\Meok.exe", r"Software\Classes\Meok.Document",
        r"Software\Classes\SystemFileAssociations\.pdf\shell\MeokEdit"]
USER_FILES = ("settings.ini", "history.tsv", "session.tsv", "backup/a.pdf", "recovery/b.pdf")
bad = []


def check(name, ok, detail=""):
    print("%-6s %s%s" % ("ok" if ok else "FAILED", name, "" if ok or not detail else ": " + str(detail)), flush=True)
    if not ok:
        bad.append(name)
    return ok


def sha(data):
    return hashlib.sha256(data).hexdigest()


def reg(key, value=""):
    """A value of HKEY_CURRENT_USER, or None."""
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k:
            return winreg.QueryValueEx(k, value)[0]
    except OSError:
        return None


def has_key(key):
    import winreg
    try:
        winreg.CloseKey(winreg.OpenKey(winreg.HKEY_CURRENT_USER, key))
        return True
    except OSError:
        return False


def wait_until(what, seconds=60):
    end = time.monotonic() + seconds
    while not what() and time.monotonic() < end:
        time.sleep(0.5)
    return what()


def main():
    ap = argparse.ArgumentParser(description="install check of a Meok release")
    ap.add_argument("--dir", required=True)
    a = ap.parse_args()
    if sys.platform != "win32":
        print("this check needs Windows")
        return 2
    d, local = Path(a.dir).resolve(), Path(os.environ["LOCALAPPDATA"])
    inst, data = local / "Programs" / "Meok", local / "Meok"
    lnk = Path(os.environ["APPDATA"]) / "Microsoft/Windows/Start Menu/Programs/Meok.lnk"
    there = [str(p) for p in (inst, data) if p.exists()] + ["HKCU\\" + k for k in KEYS if has_key(k)]
    if there:
        print("Meok or its data is already on this computer; nothing was done: " + ", ".join(there))
        return 2

    setups = sorted(d.glob("Meok-Setup-*.exe"))
    if not check("one installer", len(setups) == 1, [p.name for p in setups]):
        return 1
    setup = setups[0]
    ver = re.fullmatch(r"Meok-Setup-(.+)\.exe", setup.name).group(1)
    names = [setup.name, "Meok-portable-%s.zip" % ver, "Meok-source-%s.zip" % ver]

    sums = {}
    for line in (d / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
        if line.strip():
            h, n = line.split(None, 1)
            sums[n.lstrip("*").strip()] = h
    for n in names:
        check("checksum of " + n, (d / n).is_file() and sums.get(n) == sha((d / n).read_bytes()))
    if bad:
        return 1
    with zipfile.ZipFile(d / names[1]) as z:
        portable = {i.filename.split("/")[-1]: sha(z.read(i)) for i in z.infolist() if i.filename.lower().endswith(".exe")}

    pdf_before = reg(r"Software\Classes\.pdf")

    def install(what):
        r = subprocess.run([str(setup), "/S"], timeout=180)
        check(what, r.returncode == 0, "exit code %s" % r.returncode)
        for n in ("Meok.exe", "meok-cli.exe"):
            check("  %s is the program of the portable version" % n, (inst / n).is_file() and sha((inst / n).read_bytes()) == portable.get(n))
        check("  Windows lists version " + ver, reg(UNINST, "DisplayVersion") == ver, reg(UNINST, "DisplayVersion"))

    def uninstall(what, *opts):
        subprocess.run([str(inst / "uninstall.exe"), "/S", *opts], timeout=180)          # it goes on in a copy of itself, so wait for the folder
        check(what, wait_until(lambda: not inst.exists() and not has_key(UNINST)), [p.name for p in inst.glob("*")] if inst.exists() else "")
        check("  no registry key and no shortcut is left", not [k for k in KEYS if has_key(k)] and not lnk.exists(), [k for k in KEYS if has_key(k)])
        check("  the PDF file type is as before", reg(r"Software\Classes\.pdf") == pdf_before)

    install("install")
    check("  shortcut in the Start menu", lnk.is_file())
    check("  the right-click entry starts this program", str(inst / "Meok.exe").lower() in (reg(KEYS[4] + r"\command") or "").lower(), reg(KEYS[4] + r"\command"))
    check("  the PDF file type is as before", reg(r"Software\Classes\.pdf") == pdf_before)
    r = subprocess.run([str(inst / "meok-cli.exe"), "version"], capture_output=True, timeout=60)
    out = r.stdout.decode("utf-8", "replace").strip()
    check("  the installed command line says its version", r.returncode == 0 and '"version":"%s"' % ver in out, (r.returncode, out[:200]))
    r = subprocess.run([sys.executable, str(Path(__file__).resolve().parent / "regress" / "t_redact_cli.py"), "--exe", str(inst / "meok-cli.exe")], timeout=600)
    check("  the installed program redacts (t_redact_cli.py)", r.returncode == 0)

    want = {}
    for n in USER_FILES:
        p = data / n
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b"install check: " + n.encode())
        want[n] = p.read_bytes()
    searches = tuple(int(n) for n in ver.split(".")[:2]) >= (1, 2)                     # the folder search came with 1.2: an older release has no index to remove
    index = data / "index" / "text"                                                  # kept by an update, gone with the program
    if searches:
        index.parent.mkdir()
        index.write_bytes(b"install check")

    def kept():
        return [n for n in USER_FILES if not (data / n).is_file() or (data / n).read_bytes() != want[n]]

    install("install over itself")
    check("  the user's files are unchanged", not kept() and index.is_file() == searches, kept())
    uninstall("uninstall")
    check("  the user's files are unchanged", not kept(), kept())
    if searches:
        check("  the index of the folder search is gone", not index.parent.exists())
    install("install again")
    uninstall("uninstall with the user's files", "/DELBACKUPS", "/DELSETTINGS")
    left = [str(p.relative_to(data)) for p in data.rglob("*")] if data.exists() else []
    check("  no file of the user is left", not left, left)
    print("%s: %s" % (ver, "every check passed" if not bad else "%d checks FAILED" % len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
