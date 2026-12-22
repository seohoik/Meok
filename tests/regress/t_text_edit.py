#!/usr/bin/env python3
"""t_text_edit.py: replacing the text of a line, and what the rewritten page keeps (1.0.2).

    python3 tests/regress/t_text_edit.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep]

--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed.

labels_*   Chrome puts a label (/ActualText) on every space. Taking out one labelled space must not take the labels of the others, but a label whose own text was removed or
           shortened has to go, as has any label that cannot be told apart from it.
two_fonts  digits and words of one line in two fonts are one piece of text.
own_codes  an embedded font whose character map holds numbers of its own (LibreOffice): it must not be asked for a digit that the page does not show.
stand_in   a font that stands in for one that is not installed keeps the widths of its own letters.
outline_*  bold made by outlining the letters keeps its line width, and text put in its place is outlined too."""
import argparse
import json
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

RRN = "900101-1234568"                                                                          # made up


def cmap(pairs):
    rows = "\n".join("<%02X> <%04X>" % p for p in pairs)
    return ("/CIDInit /ProcSet findresource begin 12 dict begin begincmap /CMapName /X def /CMapType 2 def 1 begincodespacerange <00> <FF> endcodespacerange\n"
            "%d beginbfchar\n%s\nendbfchar endcmap CMapName currentdict /CMap defineresource pop end end" % (len(pairs), rows)).encode()


def own_code_font(n):
    """A small TrueType font: glyph g is a box of its own width, and its character map says that code g is glyph g."""
    glyf, loca = b"", [0, 0]
    for g in range(1, n):
        w = 100 + 8 * g
        glyf += struct.pack(">hhhhh", 1, 0, 0, w, 700) + struct.pack(">HH", 3, 0) + b"\x01" * 4 + struct.pack(">hhhh", 0, 0, w, 0) + struct.pack(">hhhh", 0, 700, 0, -700)
        glyf += b"\0" * (-len(glyf) % 4)
        loca.append(len(glyf))
    t = {
        b"cmap": struct.pack(">HHHHI", 0, 1, 1, 0, 12) + struct.pack(">HHH", 0, 262, 0) + bytes(c if c < n else 0 for c in range(256)),
        b"glyf": glyf,
        b"head": struct.pack(">IIIIHHQQhhhhHHhhh", 0x10000, 0x10000, 0, 0x5F0F3CF5, 3, 1000, 0, 0, 0, 0, 1000, 800, 0, 8, 2, 1, 0),
        b"hhea": struct.pack(">IhhhHhhhhhhhhhhhH", 0x10000, 800, -200, 0, 1000, 0, 0, 1000, 1, 0, 0, 0, 0, 0, 0, 0, n),
        b"hmtx": struct.pack(">Hh", 600, 0) * n,
        b"loca": struct.pack(">%dI" % len(loca), *loca),
        b"maxp": struct.pack(">IHHHHHHHHHHHHHH", 0x10000, n, 4, 1, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0),
    }
    head, body, off = struct.pack(">IHHHH", 0x10000, len(t), 64, 2, len(t) * 16 - 64), b"", 12 + 16 * len(t)
    for k in sorted(t):
        d = t[k] + b"\0" * (-len(t[k]) % 4)
        head += k + struct.pack(">III", sum(struct.unpack(">%dI" % (len(d) // 4), d)) & 0xFFFFFFFF, off + len(body), len(t[k]))
        body += d
    return head + body


def make_pdf(path: Path, content, fonts, extra=()):
    """fonts: the /Font resources; extra: more objects from number 5 on, as bytes or (dictionary, stream)."""
    objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            ("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << %s >> >> /Contents 4 0 R >>" % fonts).encode(), ("", content.encode("latin-1")), *extra]
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        if isinstance(o, tuple):
            o = ("<< %s /Length %d >>\nstream\n" % (o[0], len(o[1]))).encode() + o[1] + b"\nendstream"
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    path.write_bytes(out + b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref))


def content(path: Path):
    """Every stream of the file, unpacked."""
    parts = []
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", path.read_bytes(), re.S):
        try:
            parts.append(zlib.decompress(m.group(1)))
        except zlib.error:
            parts.append(m.group(1))
    return b"\n".join(parts)


def words(s):
    """The text as Chrome writes it: a space is code 1, which stands for U+0001, under a label that says that it is a space."""
    return " ".join("(%s) Tj" % w if w != " " else "/Span<</ActualText ( )>>BDC <01> Tj EMC" for w in re.split("( )", s))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-text-edit-"))
    work.mkdir(parents=True, exist_ok=True)

    def cli(*args):
        r = subprocess.run(shlex.split(a.runner) + [str(Path(a.exe).resolve()), *args], cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
        try:
            return r.returncode, json.loads(r.stdout.decode("utf-8", "replace"))
        except ValueError:
            return r.returncode, {}

    def run(name, args, check):
        """args: the command and its options; check(output streams, the first replacement) lists what is wrong."""
        rc, doc = cli(args[0], name + ".pdf", *args[1:], "-o", name + ".out.pdf")
        if rc != 0:
            return name, ["exit status %d: %s" % (rc, json.dumps(doc.get("error"), ensure_ascii=False)[:300])]
        return name, check(content(work / (name + ".out.pdf")), (doc.get("replaced") or [{}])[0])

    def edit(old, new, *more):
        return ["replace-text", "--find", old, "--with", new, *more]

    def expect(what, got, want):
        return [] if got == want else ["%s: %s, not %s" % (what, got, want)]

    def found(name, text):
        rc, doc = cli("text", name + ".out.pdf", "--find", text)
        return (doc.get("find") or {}).get("hits")

    chrome = "/F1 5 0 R"
    chrome_font = [b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding << /Differences [1 /space] >> /ToUnicode 6 0 R >>",
                   ("", cmap([(1, 1)] + [(c, c) for c in range(33, 127)]))]
    plain = [b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>", b"<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman >>"]
    labels = lambda c: c.count(b"/ActualText")
    width = lambda c: len(re.findall(rb"(?<![\d.])0?\.4 w", c))
    failed = 0
    try:
        lines = "BT /F1 12 Tf 40 700 Td %s 0 -20 Td %s ET" % (words("The term is 36 months from today"), words("A second line with five more spaces"))
        make_pdf(work / "labels_edit.pdf", lines, chrome, chrome_font)
        number = "/Span<</ActualText (%s)>>BDC (%s) Tj EMC" % (RRN, RRN)
        make_pdf(work / "labels_redact.pdf", "BT /F1 12 Tf 40 700 Td %s %s 0 -20 Td %s ET" % (words("Number "), number, words("A second line with spaces")), chrome, chrome_font)
        form = [("/Type /XObject /Subtype /Form /BBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >> >>", ("BT /F1 12 Tf 40 700 Td %s %s ET" % (words("In a form "), number)).encode())]
        make_pdf(work / "labels_form.pdf", "/X0 Do BT /F1 12 Tf 40 600 Td %s ET" % words("on the page itself"), chrome + " >> /XObject << /X0 7 0 R", chrome_font + form)
        # two spans with one label: cut 1 (40 to about 60 pt) out of the first; the spaces at the top left go whole, so that the counts differ
        same = lambda first, second: ("BT /F1 12 Tf 40 760 Td %s ET BT /F1 12 Tf 40 700 Td /Span<</ActualText (the label)>>BDC (%s) Tj EMC ET "
                                      "BT /F1 12 Tf 40 600 Td /Span<</ActualText (the label)>>BDC (%s) Tj EMC ET" % (words("a b"), first, second))
        make_pdf(work / "labels_same.pdf", same("WWWWWWWW", "WWWWWWWW"), chrome, chrome_font)
        make_pdf(work / "labels_short.pdf", same("WWWWWWWW", "WWWWWW"), chrome, chrome_font)
        make_pdf(work / "two_fonts.pdf", "BT /F1 12 Tf 40 700 Td (Term ) Tj /F2 12 Tf (36) Tj /F1 12 Tf (months, then more) Tj ET", "/F1 5 0 R /F2 6 0 R", plain)
        n = 90
        shown = [0x33, 0x36] + [0xAC00 + 28 * 21 * (i % 19) + 28 * (i % 21) + i for i in range(n - 3)]            # code 1 is "3", code 2 is "6", then Hangul
        own = [("<< /Type /Font /Subtype /TrueType /BaseFont /ABCDEF+OwnCodes /FirstChar 1 /LastChar %d /Widths [%s] /FontDescriptor 6 0 R /ToUnicode 8 0 R >>"
                % (n - 1, " ".join(["600"] * (n - 1)))).encode(),
               b"<< /Type /FontDescriptor /FontName /ABCDEF+OwnCodes /Flags 4 /FontBBox [0 0 1000 800] /ItalicAngle 0 /Ascent 800 /Descent -200 /CapHeight 700 /StemV 80 /FontFile2 7 0 R >>",
               ("", own_code_font(n)), ("", cmap(list(enumerate(shown, 1))))]
        hangul = "".join("%02X" % c for c in range(3, 30))
        for name in ("own_codes_new", "own_codes_known"):
            make_pdf(work / (name + ".pdf"), "BT /F1 12 Tf 40 700 Td <%s> Tj 0 -30 Td <0102> Tj ET" % hangul, "/F1 5 0 R", own)
        heading = "0 g 0 G q BT /F1 20 Tf 2 Tr 0.4 w 40 700 Td (Heading in bold) Tj ET Q BT /F1 12 Tf 40 660 Td (Some more text) Tj ET"
        for name in ("outline_untouched", "outline_edited", "outline_redacted"):
            make_pdf(work / (name + ".pdf"), heading, "/F1 5 0 R", plain)
        mono = [("<< /Type /Font /Subtype /TrueType /BaseFont /NoSuchTypewriter /Encoding /WinAnsiEncoding /FirstChar 32 /LastChar 126 /Widths [%s] /FontDescriptor 6 0 R >>" % " ".join(["600"] * 95)).encode(),
                b"<< /Type /FontDescriptor /FontName /NoSuchTypewriter /Flags 33 /FontBBox [0 -200 600 900] /ItalicAngle 0 /Ascent 900 /Descent -200 /CapHeight 700 /StemV 80 >>"]
        make_pdf(work / "stand_in.pdf", "BT /F1 20 Tf 40 700 Td (iiWW end) Tj ET", "/F1 5 0 R", mono)

        def steps(c):
            x = [float(m) for m in re.findall(rb"([\d.]+) [\d.]+ Tm", c) if float(m) > 0][:4]
            return x[1] - x[0], x[2] - x[1], x[3] - x[2]                                         # i to W, W to i, i to W

        jobs = [
            lambda: run("labels_edit", edit("36 months", "2 years or so"),        # 12 spaces, 3 of them in the text that is replaced or moves
                        lambda c, r: expect("labels", labels(c), 9) + expect("found", found("labels_edit", "second line with five"), 1)),
            lambda: run("labels_redact", ["redact", "--pii", "rrn", "--rect", "1:78,80,86,96"],
                        lambda c, r: expect("the number is left", RRN.encode() in c or RRN.encode().hex().encode() in c, False) + expect("labels", labels(c), 4)),
            lambda: run("labels_form", ["redact", "--pii", "rrn", "--rect", "1:51,80,54,96"],
                        lambda c, r: expect("the number is left", RRN.encode() in c or RRN.encode().hex().encode() in c, False) + expect("labels", labels(c), 5)),
            lambda: run("labels_same", ["redact", "--rect", "1:40,80,60,96", "--rect", "1:40,20,60,36"], lambda c, r: expect("labels", labels(c), 1)),
            lambda: run("labels_short", ["redact", "--rect", "1:40,80,60,96", "--rect", "1:40,20,60,36"], lambda c, r: expect("labels", labels(c), 0)),
            lambda: run("two_fonts", edit("36months", "120days"), lambda c, r: expect("text", r.get("new"), "Term 120days, then more")),
            lambda: run("stand_in", edit("iiWW", "iWiW"), lambda c, r: expect("tier", r.get("font", {}).get("tier"), 3) + expect("W is wider than i: %.1f %.1f %.1f" % steps(c), steps(c)[1] > 1.5 * max(steps(c)[0], steps(c)[2]), True)),
            lambda: run("own_codes_new", edit("36", "17"), lambda c, r: expect("text", r.get("new"), "17") + expect("written with the document's font", r.get("font", {}).get("tier") == 1, False)),
            lambda: run("own_codes_known", edit("36", "63"),
                        lambda c, r: expect("text", r.get("new"), "63") + expect("written with the document's font", r.get("font", {}).get("tier") == 1, True) + expect("glyphs 2 and 1", bool(re.search(rb"<0*2>.*<0*1>|<00020001>", c, re.S)), True)),
            lambda: run("outline_untouched", edit("more text", "text"), lambda c, r: expect("line widths", width(c), 1)),
            lambda: run("outline_redacted", ["redact", "--rect", "1:40,120,60,136"], lambda c, r: expect("line widths", width(c), 1)),
            lambda: run("outline_edited", edit("in bold", "outlined"), lambda c, r: expect("outlined pieces", min(c.count(b"2 Tr"), width(c)) > 1, True)),
        ]
        with ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda j: j(), jobs):
                failed += bool(bad)
                print("%-18s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
