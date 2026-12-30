#!/usr/bin/env python3
"""t_redact_ui.py: the review panel, the selection and the "verified" line of the window (1.0.1).

    python3 tests/regress/t_redact_ui.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep]

Each case drives the real window with a script (--selftest-ui), then looks at the file it saved or at the state it was left in. --runner: a command in front of the program (`wine` on
Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import json
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

A, B, C = "900101-1234568", "850505-2345674", "901231-1234567"                       # made up
ROWS, COLS = 40, 8


def make_pdf(path: Path, lines, box=(612, 792), extra=(), root=""):
    """One page; lines: (x, y from the bottom, size, text). extra: more objects, from number 6 on; root: more keys of the catalogue."""
    body = "BT " + " ".join("/F1 %g Tf 1 0 0 1 %g %g Tm (%s) Tj" % (s, x, y, t) for x, y, s, t in lines) + " ET"
    objs = ["<< /Type /Catalog /Pages 2 0 R %s >>" % root, "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>" % box,
            "<< /Length %d >>\nstream\n%s\nendstream" % (len(body), body), "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>", *extra]
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode("latin-1"))
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    path.write_bytes(out)


def deep_form(path: Path):
    """A form with more levels than the search reads (32), and a number in the last one."""
    make_pdf(path, TWO, extra=["<< /T (f%d) /Kids [%d 0 R] >>" % (i, 7 + i) for i in range(40)] + ["<< /T (last) /FT /Tx /V (010-2345-6789) >>"], root="/AcroForm << /Fields [6 0 R] >>")


def content(path: Path):
    """The bytes of the file and of every compressed stream in it."""
    data = path.read_bytes()
    parts, at = [data], 0
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        try:
            parts.append(zlib.decompressobj().decompress(data[at:].lstrip(b"\r\n")))
        except zlib.error:
            pass
    return b"\n".join(parts)


OPEN = "settings-set SaveNoticeShown 1\nopen in.pdf\nwait-idle 20000\n"
SCAN = "cmd CmdPiiScan\nsleep 200\nwait-idle 10000\nsleep 200\n"
APPLY = """cmd CmdRedactApply
sleep 300
red-confirm-set target out.pdf
red-confirm ok
wait-file out.pdf 20000
wait-idle 10000
sleep 700
vd-click close
sleep 200
"""
END = "dump-state end\nquit\n"


def digits_gone(d, state):
    c = content(d / "out.pdf")
    bad = ["%s is still in the file" % k for k in (b"900101-1", b"850505-2", b"1234568", b"2345674") if k in c]
    return bad + ([] if b"900101-" in c else ["the date is gone too"])


def one_left(d, state):
    """The first number was unticked by hand: it stays, the other one loses seven digits."""
    c = content(d / "out.pdf")
    return ([] if A.encode() in c else ["the number that was unticked by hand was removed"]) + (["the ticked number is still in the file"] if b"850505-2" in c else [])


def back_to_list(d, state):
    p = state["redact"]["panel"]
    return [] if (p["rrn_mask"], p["hits"], p["scanning"]) == (0, 2, False) else ["after a cancelled search the panel shows mask %s for a list of %d made with 0" % (p["rrn_mask"], p["hits"])]


def name_found(d, state):
    p = state["redact"]["panel"]
    return [] if p["name_count"] == 1 and p["hits"] == 3 else ["%d name(s) in the list, %d item(s) found, not 3" % (p["name_count"], p["hits"])]


def cells_gone(d, state):
    c = content(d / "out.pdf")
    left = sum(b"C%03d" % i in c for i in range(ROWS * COLS))
    return ["%d of %d cells are still in the file" % (left, ROWS * COLS)] if left else []


def status_is(want):
    def check(d, state):
        r = state["redact"]
        text = r["status_text"] + r["dialog"]["last_word"] if "dialog" in r else r["status_text"]
        return [] if ("검증" in text or "erif" in text) == want else ["the status bar says %r" % text]
    return check


def possible_number(d, state):
    """The saved file holds a number that the search does not list: the result is amber and says so."""
    v = state["redact"]["dialog"]
    return [] if (v["banner"], v.get("possible"), v["passed"]) == ("possible", 1, True) else ["the result is %r with %r possible number(s)" % (v["banner"], v.get("possible"))]


def said_incomplete(d, state):
    """The search could not read the whole form: the list says so."""
    codes = [w["code"] for w in state["redact"]["panel"]["warnings"]]
    return [] if codes == ["NONPAGE_SCAN_INCOMPLETE"] else ["the notices of the list are %s" % codes]


TWO = [(40, 700, 12, "Resident %s end" % A), (40, 660, 12, "Resident %s end" % B), (40, 620, 12, "Signed by Alice Example today")]
TABLE = [(30 + 70 * (i % COLS), 760 - 18 * (i // COLS), 8, "C%03d" % i) for i in range(ROWS * COLS)]
ODD_MARK = [(40, 700, 12, "Resident %s end" % A), (40, 660, 12, "Other 900101 # 1234567 end")]                # a number sign is no mark of the search
# name: (page, script, check)
CASES = {
    "mask_after_search": (TWO, OPEN + SCAN + "pii-button rrn7\nsleep 300\nwait-idle 10000\n" + APPLY + END, digits_gone),
    "mask_during_search": (TWO, OPEN + "pii-delay 1200\ncmd CmdPiiScan\nsleep 200\npii-button rrn7\npii-delay 0\nsleep 1800\nwait-idle 10000\n" + APPLY + END, digits_gone),
    "mask_keeps_ticks": (TWO, OPEN + SCAN + "pii-row 1\nsleep 100\npii-button rrn7\nsleep 300\nwait-idle 10000\n" + APPLY + END, one_left),
    "mask_search_cancelled": (TWO, OPEN + SCAN + "pii-delay 3000\npii-button rrn7\nsleep 200\nkey Esc\nsleep 600\nwait-idle 10000\n" + END, back_to_list),
    "name_during_search": (TWO, OPEN + "pii-delay 1200\ncmd CmdPiiScan\nsleep 200\npii-focus name\ntype \"Alice Example\"\npii-button plus\npii-delay 0\nsleep 1800\nwait-idle 10000\n" + END, name_found),
    "form_not_read": (deep_form, OPEN + SCAN + END, said_incomplete),
    "possible_number": (ODD_MARK, OPEN + SCAN + APPLY.replace("vd-click close\nsleep 200\n", "") + END, possible_number),
    "select_all_table": (TABLE, OPEN + "cmd CmdSelectAll\nsleep 500\ncmd CmdMarkSelection\nsleep 300\n" + APPLY + END, cells_gone),
    "status_after_save": (TWO, OPEN + SCAN + APPLY + END, status_is(True)),
    "status_other_file": (TWO, OPEN + SCAN + APPLY + "open other.pdf\nwait-idle 20000\nsleep 300\n" + END, status_is(False)),
}


def run_case(name, exe, runner, work: Path):
    page, script, check = CASES[name]
    d = work / name
    d.mkdir(parents=True)
    page(d / "in.pdf") if callable(page) else make_pdf(d / "in.pdf", page)
    make_pdf(d / "other.pdf", [(40, 700, 12, "Resident %s end" % C)])
    (d / "script.txt").write_text(script, encoding="utf-8")
    cmd = runner + [str(exe), "--selftest-ui", "script.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"]
    try:
        r = subprocess.run(cmd, cwd=d, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        return name, ["the program did not end within 120 s"]
    res, st = d / "out" / "result.json", d / "out" / "end.json"
    if r.returncode != 0:
        return name, ["exit status %d: %s" % (r.returncode, (res.read_text("utf-8") if res.exists() else r.stderr.decode("utf-8", "replace"))[:400])]
    if not st.exists():
        return name, ["no state file"]
    if "out.pdf" in script and not (d / "out.pdf").exists():
        return name, ["the redacted file was not written"]
    return name, check(d, json.loads(st.read_text("utf-8")))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-redact-ui-"))
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda n: run_case(n, Path(a.exe).resolve(), shlex.split(a.runner), work), CASES):
                failed += bool(bad)
                print("%-24s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
