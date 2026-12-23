#!/usr/bin/env python3
"""release_notes.py: is this tree ready to be released, and the text of the release page. Used by .github/workflows/publish.yml.

    python3 -I tools/release_notes.py --check                     every place that names the version names the one of VERSION, and CHANGELOG.md has its dated section
    python3 -I tools/release_notes.py --dist dist --out FILE      the section of CHANGELOG.md, the Korean summary first, with the files of dist/ and their SHA-256

Exit status 1 and one line for each problem when something does not fit. Python standard library only."""
import argparse
import hashlib
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
KOREAN = "### 한국어 요약"
FILES = (("Meok-Setup-%s.exe", "설치 파일 / installer"), ("Meok-portable-%s.zip", "무설치판 / portable version"), ("Meok-source-%s.zip", "소스 코드 / source code (AGPL-3.0)"))


def text(rel):
    return (ROOT / rel).read_text(encoding="utf-8-sig")


def version():
    kv = dict(line.strip().split("=", 1) for line in text("VERSION").splitlines() if "=" in line and not line.startswith("#"))
    return kv["version"], kv["date"]


def section(ver, date):
    """The text below the heading of this version in CHANGELOG.md, or None."""
    m = re.search(r"^## %s \(%s\)\n(.*?)(?=^## |\Z)" % (re.escape(ver), re.escape(date)), text("CHANGELOG.md"), re.M | re.S)
    return m.group(1).strip() if m else None


def problems(ver, date):
    bad = []
    s = section(ver, date)
    if s is None:
        bad.append("CHANGELOG.md has no heading '## %s (%s)'" % (ver, date))
    elif s.count(KOREAN) != 1:
        bad.append("the section of %s in CHANGELOG.md needs one part '%s'" % (ver, KOREAN))
    for rel, want in (("app/res/app.manifest", 'version="%s.0"' % ver), ("BUILDING.md", "# Building Meok %s from this source" % ver), ("LICENSES/NOTICE.txt", "Meok-source-%s.zip" % ver),
                      ("docs/release/README-ko.txt", "Meok-source-%s.zip" % ver), ("docs/release/README-ko.txt", "== %s에서 달라진 점 ==" % ver)):
        if want not in text(rel):
            bad.append("%s does not say: %s" % (rel, want))
    return bad


def notes(ver, date, dist):
    sums = dict(reversed(line.split(None, 1)) for line in (dist / "SHA256SUMS").read_text(encoding="utf-8").splitlines() if line.strip())
    rows = ""
    for name, what in FILES:
        name %= ver
        if sums.get(name) != hashlib.sha256((dist / name).read_bytes()).hexdigest():
            sys.exit("release_notes: %s does not match SHA256SUMS" % name)
        rows += "| `%s` | %s | `%s` |\n" % (name, what, sums[name])
    english, korean = section(ver, date).split(KOREAN)
    return "%s\n\n%s\n\n### 파일 / Files\n\n| File | | SHA-256 |\n|---|---|---|\n%s\n---\n\n%s\n" % (KOREAN, korean.strip(), rows, english.strip())


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--dist", type=Path)
    ap.add_argument("--out", type=Path)
    a = ap.parse_args()
    ver, date = version()
    bad = problems(ver, date)
    for b in bad:
        print("release_notes: " + b, file=sys.stderr)
    if bad:
        return 1
    if a.dist:
        t = notes(ver, date, a.dist)
        a.out.write_text(t, encoding="utf-8", newline="\n") if a.out else sys.stdout.write(t)
    else:
        print("Meok %s of %s is ready to be released" % (ver, date))
    return 0


if __name__ == "__main__":
    sys.exit(main())
