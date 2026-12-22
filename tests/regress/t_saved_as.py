#!/usr/bin/env python3
"""t_saved_as.py: after a save under another name the window must follow the new file (1.0.1).

Up to 1.0.0 a redaction or a Save As that finished while the page organiser held unsaved page changes left the window on the original's path, although the session went on from the
copy: the next Ctrl+S wrote the redacted copy over the original. Each case drives the real window with a script (--selftest-ui), then compares the original byte for byte.

    python3 tests/regress/t_saved_as.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep]

--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import hashlib
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path


NUMBER = b"900101-1234568"                                                           # made up


def make_pdf(path: Path, pages=3):
    """A small document: one line of text per page, a (made-up) resident number on the first."""
    objs = ["<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Count %d /Kids [%s] >>" % (pages, " ".join("%d 0 R" % (4 + 2 * i) for i in range(pages))),
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    for i in range(pages):
        text = "Resident %s end" % NUMBER.decode() if i == 0 else "Page %d" % (i + 1)
        body = "BT /F1 12 Tf 40 240 Td (%s) Tj ET" % text
        objs.append("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % (5 + 2 * i))
        objs.append("<< /Length %d >>\nstream\n%s\nendstream" % (len(body), body))
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode("latin-1"))
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    path.write_bytes(out)


START = """settings-set SaveNoticeShown 1
open orig.pdf
wait-idle 20000
"""
PLAN = """org-open
wait-idle 10000
org-click 2
org-cmd rotate-right
org-assert-dirty 1
"""
REDACT = """drag-pt 1 30 45 260 70
sleep 300
cmd CmdMarkSelection
sleep 300
cmd CmdRedactApply
sleep 300
red-confirm-set target copy.pdf
red-confirm ok
wait-file copy.pdf 20000
wait-idle 10000
sleep 700
vd-click close
sleep 200
"""
EDIT = """drag-pt 1 30 45 260 70
sleep 300
cmd CmdHighlight
sleep 500
wait-idle 5000
"""
SAVE = """cmd CmdSave
sleep 700
wait-idle 10000
"""
END = """dump-state end
quit
"""
# name: script
CASES = {
    "redact": START + REDACT + EDIT + SAVE + END,                                     # nothing in the way: this always worked
    "redact_organiser": START + PLAN + REDACT + "org-assert-dirty 1\n" + EDIT + SAVE + END,
    "redact_organiser_save": START + PLAN + REDACT + "org-save\nsleep 1500\nwait-idle 10000\n" + END,
    "save_as_organiser": START + PLAN + EDIT + "save-as copy.pdf\nwait-file copy.pdf 20000\nwait-idle 10000\nsleep 500\norg-assert-dirty 1\n" + EDIT + SAVE + END,
}


def holds(path: Path, what: bytes):
    """Is this text in the file, as it stands or in a compressed stream?"""
    data = path.read_bytes()
    if what in data:
        return True
    at = 0
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        try:
            if what in zlib.decompressobj().decompress(data[at:].lstrip(b"\r\n")):
                return True
        except zlib.error:
            pass
    return False


def run_case(name, script, exe, runner, work: Path):
    d = work / name
    d.mkdir(parents=True)
    make_pdf(d / "orig.pdf")
    before = hashlib.sha256((d / "orig.pdf").read_bytes()).hexdigest()
    (d / "script.txt").write_text(script, encoding="utf-8")
    cmd = runner + [str(exe), "--selftest-ui", "script.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"]
    try:
        r = subprocess.run(cmd, cwd=d, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        return name, ["the program did not end within 120 s"]
    bad = []
    res = d / "out" / "result.json"
    if r.returncode != 0:
        bad.append("exit status %d: %s" % (r.returncode, (res.read_text("utf-8") if res.exists() else r.stderr.decode("utf-8", "replace"))[:400]))
    if hashlib.sha256((d / "orig.pdf").read_bytes()).hexdigest() != before:
        bad.append("THE ORIGINAL WAS OVERWRITTEN")
    if not (d / "copy.pdf").exists():
        bad.append("the copy was not written")
    elif name.startswith("redact") and holds(d / "copy.pdf", NUMBER):
        bad.append("the copy still holds the number")
    elif name == "redact_organiser_save" and not holds(d / "copy.pdf", b"/Rotate 90"):
        bad.append("the page change of the organiser is not in the copy")
    st = d / "out" / "end.json"
    if st.exists():
        p = json.loads(st.read_text("utf-8"))["frame"].get("path") or ""
        if os.path.basename(p.replace("\\", "/")) != "copy.pdf":
            bad.append("the window is on %r, not on the copy" % p)
    else:
        bad.append("no state file")
    return name, bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-saved-as-"))
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            jobs = [ex.submit(run_case, n, s, Path(a.exe).resolve(), shlex.split(a.runner), work) for n, s in CASES.items()]
            for j in jobs:
                name, bad = j.result()
                failed += bool(bad)
                print("%-24s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
