#!/usr/bin/env python3
"""t_redact_neighbours.py: what a redaction has to leave alone, and that the result can be saved (1.1.0): the lines above and below a mark, the next letter of a tight line, words that contain the letters of a
name, another person's date of birth that is the end of a number, a font whose designer has the name, and the time for a long list.

    python3 tests/regress/t_redact_neighbours.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep]

--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import base64
import json
import math
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

# every name and number is made up. The font has three glyphs, all boxes, and names 조정현 as its designer
FONT = zlib.decompress(base64.b64decode(
    "eNqFUT1IQlEYPe/ep2jYj2FLQzwhrC2wkAIhMoOWCqohGqqHmkL+pQYGDY2NDtXU0hrtLQ7h5NjU4hQ0BI0ZtMTr3OcjzKA+uNxzvvO97zv3e9AA9OEUEsbaxlR4KRjXAW2S2b1EzizChwvyc/KZdPZ4/6l1eEP+QL6aSZlJM7p4RXzLE8kw4VrW"
    "PoifecYzuUrVXcIl68/IfdlCwsQoZsib5J6cWS3CBTe5h9zIm7nU9VuL9cIg3y4WyhX6YogTpUN55ZnLv97tDkbfIeULeiPMkraoE0kIJ8dvpGHNss8W9aTWtjt1h7QzErqjiF99pQhpNbrV8X/86D7P4LWAWMeDNNDsqTeUZ4SVOxFSL7Dnq5cHHGcB"
    "zlU70R2HMctSPS3Luv+e1s/dTpCpDdS4AX4/7Q/6w9qOqH/G4SjtbqXRrTS6lVpHgT0zolzoXtYNdXZFLDBA1sFe/sMxGw87eAUpFHCATd5lVLDOO40jZGGi1Cw2Rx5154V/xBcVbVOH"))
NAME, NUMBER = "조정현", "010-2345-6789"
TAIL = ("750927-2590727", "590727-1034567")                                    # the last six digits of the first number are the date in front of the second one


def tu(text):
    """A ToUnicode table for a one-byte font: the n-th different character of text is the code 33 + n, and the function that writes a string in it."""
    chars = sorted(set(text))
    m = {c: 33 + i for i, c in enumerate(chars)}
    rows = "\n".join("<%02X> <%s>" % (m[c], c.encode("utf-16-be").hex()) for c in chars)
    cm = "/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapType 2 def 1 begincodespacerange <00> <FF> endcodespacerange %d beginbfchar\n%s\nendbfchar endcmap end end" % (len(chars), rows)
    return cm, lambda s: "<" + "".join("%02X" % m[c] for c in s) + ">"


def pdf(path: Path, pages, extra=(), fonts="/F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"):
    """pages: content streams; extra: further objects (str, or (dict, bytes) for a stream), the first one is object 3 + 2 * len(pages)"""
    n = len(pages)
    objs = ["<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count %d /Kids [%s] >>" % (n, " ".join("%d 0 R" % (3 + 2 * i) for i in range(n)))]
    for i, c in enumerate(pages):
        objs += ["<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << %s >> >> /Contents %d 0 R >>" % (fonts, 4 + 2 * i), ("", c.encode("latin-1"))]
    out, off = b"%PDF-1.7\n", []
    for i, o in enumerate(objs + list(extra), 1):
        off.append(len(out))
        body = o.encode("latin-1") if isinstance(o, str) else b"<< %s /Length %d >>\nstream\n%s\nendstream" % (o[0].encode("latin-1"), len(o[1]), o[1])
        out += b"%d 0 obj\n%s\nendobj\n" % (i, body)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(off) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(off) + 1, xref)
    path.write_bytes(out)


def lines(rows, pitch, size=10, spacing=0, turn=0):
    c, s = math.cos(math.radians(turn)), math.sin(math.radians(turn))
    out = "BT /F1 %d Tf %g Tc %.5f %.5f %.5f %.5f 80 500 Tm " % (size, spacing, c, s, -s, c)
    return out + (" 0 %g Td " % -(size * pitch)).join("(%s) Tj" % r for r in rows) + " ET"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-redact-neighbours-"))
    work.mkdir(parents=True, exist_ok=True)

    def cli(*args):
        r = subprocess.run(shlex.split(a.runner) + [str(Path(a.exe).resolve()), *args], cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
        try:
            return r.returncode, json.loads(r.stdout.decode("utf-8", "replace"))
        except ValueError:
            return r.returncode, {}

    def text(name):
        return "\n".join(p.get("text", "") for p in cli("text", name)[1].get("pages", []))

    def case(name, args, left, scan=None):
        """left: the text of the page after the redaction, without white space; scan: what the list of found items has to hold as well"""
        rc, doc = cli("redact", name + ".pdf", *args, "-o", name + ".out.pdf")
        bad = [] if rc == 0 else ["exit status %d: %s" % (rc, json.dumps(doc.get("error") or doc, ensure_ascii=False)[:300])]
        if rc == 0:
            if doc.get("verified") is not True:
                bad.append("not verified")
            got = "".join(text(name + ".out.pdf").split())
            want = "".join("".join(left).split())
            if got != want:
                bad.append("the page says %r, not %r" % (got, want))
        if scan:
            items = cli("pii-scan", name + ".pdf", "--types", "name")[1].get("items", [])
            if scan not in [(i.get("confidence"), i.get("checked"), "inside a longer word" in (i.get("tags") or [])) for i in items]:
                bad.append("the list does not show the letters inside the word")
        return name, bad

    def font_name():
        """The designer of the embedded font has the name of the person: it goes from the font too, and the document can be saved."""
        name, bad = case("font_designer", ["--auto"], ["성명:"])
        out = work / (name + ".out.pdf")
        raw = out.read_bytes() if out.exists() else b""
        i, fonts = 0, 0
        while (i := raw.find(b"stream\n", i)) >= 0:
            i += 7
            try:
                d = zlib.decompressobj().decompress(raw[i:])
            except zlib.error:
                d = raw[i:raw.find(b"endstream", i)]
            fonts += d[:4] == b"\0\1\0\0"
            if NAME.encode("utf-16-be") in d:
                bad.append("the font still has the name")
        return name, bad if fonts or bad else ["the font is gone"]

    def speed():
        """Four times as many pages may take a little more than four times as long, not sixty-four times."""
        t = []
        for n in (150, 600):
            page = " ".join("1 0 0 1 60 %d Tm (Tel 010-%04d-%04d, office 02-345-%04d) Tj" % (780 - 60 * k, 2000 + k, 1000 + k, 3000 + k) for k in range(6))
            pdf(work / ("long_%d.pdf" % n), ["BT /F1 11 Tf %s ET" % page] * n)
            rc, doc = cli("redact", "long_%d.pdf" % n, "--auto", "--types", "phone", "-o", "long_%d.out.pdf" % n)
            if rc != 0 or doc.get("marks", {}).get("total") != 12 * n:
                return "long_list", ["exit status %d, %s marks" % (rc, doc.get("marks", {}).get("total"))]
            t.append(max(doc.get("apply_ms", 0), 20))
        return "long_list", [] if t[1] < 10 * t[0] else ["%d ms for 150 pages, %d ms for 600" % tuple(t)]

    rows = ["Order no. 2024-118 of 12 March", "Contact %s office" % NUMBER, "Deadline 31 December 2026, 5,000,000 won"]
    rest = [r.replace(NUMBER, "") for r in rows]
    failed = 0
    try:
        for n, k in (("lines_120", dict(pitch=1.2)), ("lines_100", dict(pitch=1.0)), ("letters_tight", dict(pitch=1.6, spacing=-1.2)), ("lines_slanted", dict(pitch=1.2, turn=30)),
                     ("lines_sideways", dict(pitch=1.2, turn=90)), ("rect_120", dict(pitch=1.2))):
            pdf(work / (n + ".pdf"), [lines(rows, **k)])
        # a rectangle drawn by hand around the visible letters of the middle line (baseline at y 488 from below, 354 from above)
        rect = "1:75,%g,300,%g" % (842 - 488 - 8, 842 - 488 + 2.5)
        hangul = ["성명: " + NAME, "회의 자료: 조정 현황과 가격조정 현실화", "끝"]
        cm, enc = tu("".join(hangul))
        code = "BT /K 12 Tf 60 700 Td " + " 0 -24 Td ".join(enc(r) + " Tj" for r in hangul) + " ET"
        pdf(work / "inside_word.pdf", [code], [("", cm.encode())], "/K << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode 5 0 R >>")
        pdf(work / "tail_date.pdf", ["BT /F1 11 Tf 60 700 Td (A %s) Tj 0 -30 Td (B %s) Tj ET" % TAIL])
        cm, enc = tu("성명: " + NAME)
        n_ch = len(set("성명: " + NAME))
        pdf(work / "font_designer.pdf", ["BT /K 12 Tf 60 700 Td %s Tj ET" % enc("성명: " + NAME)],
            [("", cm.encode()), ("/Length1 %d" % len(FONT), FONT),
             "<< /Type /FontDescriptor /FontName /AAAAAA+MeokTest /Flags 4 /FontBBox [0 -200 600 800] /ItalicAngle 0 /Ascent 800 /Descent -200 /CapHeight 700 /StemV 80 /FontFile2 6 0 R >>"],
            "/K << /Type /Font /Subtype /TrueType /BaseFont /AAAAAA+MeokTest /FirstChar 33 /LastChar %d /Widths [%s] /FontDescriptor 7 0 R /ToUnicode 5 0 R >>" % (32 + n_ch, " ".join(["600"] * n_ch)))
        jobs = [
            *[lambda n=n: case(n, ["--text", NUMBER], rest) for n in ("lines_120", "lines_100", "letters_tight", "lines_slanted", "lines_sideways")],
            lambda: case("rect_120", ["--rect", rect], [rows[0], rows[2]]),
            lambda: case("inside_word", ["--auto"], ["성명:", hangul[1], hangul[2]], ("low", False, True)),
            lambda: case("tail_date", ["--auto"], ["A 750927-2", "B 590727-1"]),
            font_name,
        ]
        with ThreadPoolExecutor(max_workers=2) as ex:
            done = list(ex.map(lambda j: j(), jobs))
        done.append(speed())                                                    # by itself: it is timed
        for name, bad in done:
            failed += bool(bad)
            print("%-16s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
