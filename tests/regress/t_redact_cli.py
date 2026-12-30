#!/usr/bin/env python3
"""t_redact_cli.py: what `redact` says about pages it could not read, and about a scan result of another file (1.0.1); a title of which nothing may stay (1.1).

    python3 tests/regress/t_redact_cli.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep]

--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import json
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

NUMBER = "900101-1234568"                                                            # made up
PICTURE = "q 240 0 0 150 30 25 cm BI /W 1 /H 1 /CS /G /BPC 8 ID \x80 EI Q"            # 60 % of the page: a scan with margins


def make_pdf(path: Path, content: str, title=""):
    objs = ["<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
            "<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content), "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    if title:                                                                        # in the document's properties and in a bookmark
        objs[0] = "<< /Type /Catalog /Pages 2 0 R /Outlines 6 0 R >>"
        objs += ["<< /Type /Outlines /First 7 0 R /Last 7 0 R /Count 1 >>", "<< /Title (%s) /Parent 6 0 R /Dest [3 0 R /Fit] >>" % title, "<< /Title (%s) >>" % title]
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode("latin-1"))
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R%s >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, b" /Info 8 0 R" if title else b"", xref)
    path.write_bytes(out)


def titles(path: Path):
    raw = path.read_bytes()
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", path.read_bytes(), re.S):
        try:
            raw += zlib.decompress(m.group(1))
        except zlib.error:
            pass
    return sorted(t.decode("latin-1") for t in re.findall(rb"/Title ?\(([^)]*)\)", raw))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-redact-cli-"))
    work.mkdir(parents=True, exist_ok=True)

    def cli(*args):
        r = subprocess.run(shlex.split(a.runner) + [str(Path(a.exe).resolve()), *args], cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        text = r.stdout.decode("utf-8", "replace")
        try:
            return r.returncode, json.loads(text), text
        except ValueError:
            return r.returncode, {}, text

    def codes(doc, key):
        return [w.get("code") for w in doc.get(key) or []]

    def case(name, args, out, status, check=lambda d: True, written=True):
        rc, doc, _ = cli("redact", *args, "-o", out)
        bad = []
        if rc != status:
            bad.append("exit status %d, not %d: %s" % (rc, status, json.dumps(doc.get("error"))))
        if not check(doc):
            bad.append("the answer does not say it: scan_warnings %s, warnings %s, error %s" % (codes(doc, "scan_warnings"), codes(doc, "warnings"), doc.get("error")))
        if (work / out).exists() != written:
            bad.append("the file was %swritten" % ("not " if written else ""))
        return name, bad

    # Two names of which one is the beginning of the other, or that share letters: nothing of either stays in a title. Which of them came first in the list went by how many lines there were, so several are tried.
    def in_titles(lines, texts):
        src, dst = "t%d.pdf" % lines, "t%d%s.pdf" % (lines, "".join(t[0] + t[-1] for t in texts).replace(" ", ""))
        rc, doc, _ = cli("redact", src, *(x for t in texts for x in ("--text", t)), "--sanitize", "none", "-o", dst)
        got = titles(work / dst) if (work / dst).exists() else None
        return [] if rc == 0 and got == ["Contract of *** 2026"] * 2 else ["%d lines, %s: exit status %d, titles %s" % (lines, texts, rc, got)]

    failed = 0
    try:
        make_pdf(work / "a.pdf", "BT /F1 12 Tf 40 150 Td (Resident %s end) Tj ET" % NUMBER)
        make_pdf(work / "b.pdf", "BT /F1 12 Tf 40 150 Td (The rent is due on the 5th of each month) Tj ET")
        make_pdf(work / "scan.pdf", PICTURE)
        rc, doc, text = cli("pii-scan", "a.pdf", "--types", "rrn")
        (work / "own.json").write_text(text, encoding="utf-8")
        doc.pop("file_sha256", None)
        (work / "old.json").write_text(json.dumps(doc), encoding="utf-8")
        scanned = lambda d: "SCANNED_PAGE" in codes(d, "scan_warnings")
        unbound = lambda d: "SCAN_NOT_BOUND" in codes(d, "warnings")
        jobs = [
            ("scan_with_margins", ["scan.pdf", "--pii", "rrn,phone", "--rect", "1:1,1,9,9"], "s1.pdf", 0, scanned),
            ("scan_with_margins_strict", ["scan.pdf", "--pii", "rrn,phone", "--rect", "1:1,1,9,9", "--strict"], "s2.pdf", 5, scanned),
            ("clean_strict", ["a.pdf", "--pii", "rrn,phone", "--strict"], "s3.pdf", 0, lambda d: not codes(d, "scan_warnings")),
            ("own_scan", ["a.pdf", "--from-scan", "own.json", "--strict"], "f1.pdf", 0, lambda d: d.get("marks", {}).get("scan") == 1),
            ("other_file", ["b.pdf", "--from-scan", "own.json"], "f2.pdf", 3, lambda d: (d.get("error") or {}).get("code") == "SCAN_OTHER_FILE", False),
            ("old_scan", ["a.pdf", "--from-scan", "old.json"], "f3.pdf", 0, unbound),
            ("old_scan_strict", ["a.pdf", "--from-scan", "old.json", "--strict"], "f4.pdf", 5, unbound),
        ]
        with ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda j: case(*j), jobs):
                failed += bool(bad)
                print("%-26s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
            for n in range(1, 5):
                make_pdf(work / ("t%d.pdf" % n), "BT /F1 12 Tf 40 180 Td " + "(Contract of Lee Minjung, party one) Tj 0 -20 Td " * n + "(Lee Min is another person) Tj ET", "Contract of Lee Minjung 2026")
            pairs = [("Lee Minjung", "Lee Min"), ("Lee Min", "Lee Minjung"), ("Lee Minju", "njung"), ("njung", "Lee Minju")]
            bad = sum(ex.map(lambda j: in_titles(*j), [(n, p) for n in range(1, 5) for p in pairs]), [])
            failed += bool(bad)
            print("%-26s %s" % ("names_in_titles", "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
