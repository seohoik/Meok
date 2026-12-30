#!/usr/bin/env python3
"""t_redact_places.py: names and numbers outside the page text (bookmarks, comments), a long list of names, the second search of the saved file (1.0.1), and numbers set with wide
letter spacing (1.0.2).

    python3 tests/regress/t_redact_places.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep]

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

NAMES = ["홍길동", "김철수", "이영희"]                                                    # made up, as is every number below


def u16(s):
    return "<FEFF" + s.encode("utf-16-be").hex().upper() + ">"


def make_pdf(path: Path, content="BT /F1 12 Tf 40 700 Td (Nothing here) Tj ET", marks=(), notes=(), info="", fields=(), more=()):
    """marks: bookmark titles; notes: the keys of a text annotation, one string each; fields: the keys of a form field, one string each; more: objects that the fields point to, the first is 100."""
    n_marks, first_note = len(marks), 7 + len(marks)
    objs = ["<< /Type /Catalog /Pages 2 0 R %s %s >>" % ("/Outlines 6 0 R" if marks else "", "/AcroForm << /Fields [%s] >>" % " ".join("%d 0 R" % (first_note + i) for i in range(len(fields))) if fields else ""), "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [%s] >>"
            % " ".join("%d 0 R" % (first_note + i) for i in range(len(notes or fields))),
            "<< /Length %d >>\nstream\n%s\nendstream" % (len(content), content), "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
            "<< /Type /Outlines /First 7 0 R /Last %d 0 R /Count %d >>" % (6 + n_marks, n_marks) if marks else "<< /Unused true >>"]
    for i, t in enumerate(marks):
        objs.append("<< /Title %s /Parent 6 0 R /Dest [3 0 R /Fit] %s %s >>" % (
            u16(t), "/Prev %d 0 R" % (6 + i) if i else "", "/Next %d 0 R" % (8 + i) if i + 1 < n_marks else ""))
    for i, keys in enumerate(notes):
        objs.append("<< /Type /Annot /Subtype /Text /Rect [%d 600 %d 620] %s >>" % (40 + 30 * (i % 15), 60 + 30 * (i % 15), keys))
    for i, keys in enumerate(fields):
        objs.append("<< /Type /Annot /Subtype /Widget /F 4 /Rect [60 %d 260 %d] %s >>" % (600 - 40 * i, 630 - 40 * i, keys))
    objs += ["null"] * (99 - len(objs)) * bool(more) + list(more)
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode("latin-1"))
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R %s >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, info.encode(), xref)
    path.write_bytes(out)


def strings(path: Path):
    """Every string object of the file as text (objects in compressed streams too), one per line."""
    raw = path.read_bytes()
    parts = [raw]
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", raw, re.S):
        try:
            parts.append(zlib.decompress(m.group(1)))
        except zlib.error:
            pass
    text = []
    for p in parts:
        for m in re.finditer(rb"<([0-9A-Fa-f\s]+)>", p):
            b = bytes.fromhex(re.sub(rb"\s", b"", m.group(1)).decode().ljust(2, "0")) if len(re.sub(rb"\s", b"", m.group(1))) % 2 == 0 else b""
            text.append(b[2:].decode("utf-16-be", "replace") if b[:2] == b"\xfe\xff" else b.decode("latin-1"))
        for m in re.finditer(rb"\(((?:\\.|[^\\()])*)\)", p, re.S):
            b = re.sub(rb"\\([0-7]{1,3})", lambda k: bytes([int(k.group(1), 8) & 255]), m.group(1))
            b = re.sub(rb"\\(.)", lambda k: {b"n": b"\n", b"r": b"\r", b"t": b"\t"}.get(k.group(1), k.group(1)), b, flags=re.S)
            text.append(b[2:].decode("utf-16-be", "replace") if b[:2] == b"\xfe\xff" else b.decode("latin-1"))
    return "\n".join(text)


SPACED = ["010-2345-6789", "02-345-6789", "(031) 777-8899", "+82-10-9876-5432", "010.3456.7891", "010 4567 8912", "01056789123", "0507-234-5678", "010)6789-1234", "900101-1234568"]
UNEVEN = [0.3, -0.25, 0.1, -0.3, 0.25, -0.05, 0.2, -0.2, 0.0, -0.15, 0.3, -0.3, 0.15]              # pt, added to the letter spacing in turn


FORM = {"form:a": "010-2000-0001", "form:b": "010-2000-0002", "form:c": "010-2000-0003", "form-default:": "010-2000-0004", "form-richtext:": "010-2000-0005", "form-tooltip:": "010-2000-0006",
        "form-option:": "010-2000-0007"}                                                       # the places of a form field: a string, an array and a stream as the value, and what else can hold text

ROWS = ["900101-1234568 010-1234-5678", "010-2345-6789 02-345-6789", "1 010-9876-5432", "12 01056789123", "3 900101-1234568", "02 010-3456-7891 7"]      # more than one figure on a row
FIGURES = ["2026-12-18", "01011010011", "010234567891", "12-2026-0412", "1,234,567", "3.141592653589"]      # none of them a number to remove


def spaced(rows, gap, uneven=()):
    """A page with one row for each text and `gap` pt more than usual after every character."""
    out, k = ["BT /F1 12 Tf 40 760 Td"], 0
    for t in rows:
        out.append("[")
        for c in t:
            out.append("(%s) %.1f" % ("\\" + c if c in "()" else c, -(gap + (uneven[k % len(uneven)] if uneven else 0)) / 12 * 1000))
            k += 1
        out.append("] TJ 0 -30 Td")
    return " ".join(out) + " ET"


def page_digits(path: Path):
    """The digits that the page still draws, in the order of the file."""
    raw, out = path.read_bytes(), ""
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", raw, re.S):
        try:
            p = zlib.decompress(m.group(1))
        except zlib.error:
            p = m.group(1)
        if b" Tf" in p:
            for s in re.finditer(rb"\(((?:\\.|[^\\()])*)\)|<([0-9A-Fa-f\s]+)>", p, re.S):
                out += (s.group(1) if s.group(1) is not None else bytes.fromhex(re.sub(rb"\s", b"", s.group(2)).decode())).decode("latin-1")
    return re.sub(r"\D", "", out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-redact-places-"))
    work.mkdir(parents=True, exist_ok=True)

    def cli(*args):
        r = subprocess.run(shlex.split(a.runner) + [str(Path(a.exe).resolve()), *args], cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=90)
        text = r.stdout.decode("utf-8", "replace")
        try:
            return r.returncode, json.loads(text)
        except ValueError:
            return r.returncode, {}

    def case(name, args, status, gone=(), there=(), second=None, page=None):
        rc, doc = cli("redact", name + ".pdf", *args, "-o", name + ".out.pdf")
        bad = []
        if rc != status:
            bad.append("exit status %d, not %d: %s" % (rc, status, json.dumps(doc.get("error"), ensure_ascii=False)[:300]))
        if (work / (name + ".out.pdf")).exists():
            s = strings(work / (name + ".out.pdf"))
            left = [w for w in gone if w in s]
            if left:
                bad.append("%d of %d left: %s" % (len(left), len(gone), ", ".join(left[:3])))
            lost = [w for w in there if w not in s]
            if lost:
                bad.append("gone too: " + ", ".join(lost))
        else:
            bad.append("nothing was written")
        if second is not None:
            v = (doc.get("save") or {}).get("verify") or doc.get("verification") or {}
            if v.get("possible") != second:
                bad.append("the second search reports %s, not %d" % (v.get("possible"), second))
            if second and page and page not in [f.get("page") for f in v.get("findings", []) if f.get("check") == "V11"]:
                bad.append("page %d is not named" % page)
            if second and "0 remaining items." == v.get("summary", "")[-18:]:
                bad.append("the summary says that nothing remains")
        return name, bad

    def unticked(name):
        """Two bookmarks with the same name, the second one unticked in the scan: it stays, the first one goes."""
        rc, doc = cli("pii-scan", name + ".pdf", "--types", "name")
        items = [i for i in doc.get("items", []) if i.get("where") == "outline:title"]
        if len(items) != 2:
            return name, ["the scan lists %d of 2 bookmarks" % len(items)]
        items[1]["checked"] = False
        (work / (name + ".json")).write_text(json.dumps(doc, ensure_ascii=False), encoding="utf-8")
        got = case(name, ["--from-scan", name + ".json", "--sanitize", "hits", "--rect", "1:1,1,9,9"], 0)
        n = strings(work / (name + ".out.pdf")).count(NAMES[0]) if (work / (name + ".out.pdf")).exists() else -1
        return name, got[1] + ([] if n == 1 else ["%d bookmarks with the name are left, not 1" % n])

    def form(name, untick=None):
        """The number stands in every place of a field that can hold text. untick: only the items of this place are ticked, the others are kept."""
        args = ["--pii", "phone", "--sanitize", "hits", *box]
        if untick:
            rc, doc = cli("pii-scan", name + ".pdf", "--types", "phone")
            for i in doc.get("items", []):
                i["checked"] = i.get("where", "").startswith(untick)
            if not any(i["checked"] for i in doc.get("items", [])):
                return name, ["the scan lists nothing at %s: %s" % (untick, [i.get("where") for i in doc.get("items", [])])]
            (work / (name + ".json")).write_text(json.dumps(doc, ensure_ascii=False), encoding="utf-8")
            args = ["--from-scan", name + ".json", "--sanitize", "hits", *box]
        got = case(name, args, 0, there=["Choice", "Hint"])
        s = strings(work / (name + ".out.pdf")) if (work / (name + ".out.pdf")).exists() else ""
        want = {k: bool(untick) and not k.startswith(untick) for k in FORM}
        for p in (work / (name + ".out.pdf")).read_bytes().split(b"stream")[1::2] if s else []:
            try:
                s += "\n" + zlib.decompress(p.lstrip(b"\r\n")).decode("latin-1")
            except zlib.error:
                s += "\n" + p.decode("latin-1")
        return name, got[1] + ["%s is %s" % (k, "gone too" if w else "left") for k, w in want.items() if (FORM[k] in s) != w]

    def spacing(name, content, left):
        """`left`: the digits that may stay on the page."""
        make_pdf(work / (name + ".pdf"), content)
        got = case(name, ["--pii", "rrn,phone", "--rect", "1:1,1,9,9"], 0, second=0)
        d = page_digits(work / (name + ".out.pdf")) if (work / (name + ".out.pdf")).exists() else ""
        return name, got[1] + ([] if d == left else ["%d digits are left, not %d: %s" % (len(d), len(left), d[:60])])

    box = ["--rect", "1:1,1,9,9"]
    label = lambda n: "성명: " + n
    many = [chr(0xAC00 + 28 * (i % 19) * 21 + 28 * (i % 7)) + chr(0xAC00 + 28 * (100 + i)) for i in range(300)]      # two syllables each, all different
    many = ["김" + m for m in many]
    rich = "(<?xml version=\"1.0\"?><body xmlns=\"http://www.w3.org/1999/xhtml\"><p>Call <b>010-77</b><i>77-8888</i></p></body>)"
    cells = lambda gap: "BT /F1 12 Tf 40 700 Td (Name) Tj 100 0 Td (Resident registration no.) Tj -100 -20 Td (A. Person) Tj 100 0 Td (%s) Tj %d 0 Td (1234568) Tj ET" % ("900101", gap)
    failed = 0
    try:
        # the names are confirmed by their labels in one place and repeated without a label in others: every repeat starts at the same character
        roster = lambda names: "/Contents " + u16("\n".join(label(n) for n in names))
        make_pdf(work / "bookmarks.pdf", marks=[n + " 이력서" for n in NAMES], notes=[roster(NAMES)])
        make_pdf(work / "comments.pdf", marks=[label(n) for n in NAMES], notes=["/Contents " + u16(n + " 이력서") for n in NAMES])
        make_pdf(work / "subject.pdf", notes=["/Contents (See the file) /Subj (Call 010-7777-8888)"])
        make_pdf(work / "subject_name.pdf", notes=["/Contents (See the file) /Subj %s" % u16(label(NAMES[1]))])
        make_pdf(work / "rich_text.pdf", notes=["/Contents (See the file) /RC " + rich])
        fields = ["/FT /Tx /V (Call 010-2000-0001)", "/FT /Ch /Ff 2097152 /V [(Choice) (Call 010-2000-0002)] /Opt [(Choice) (Two)]", "/FT /Tx /V 100 0 R", "/FT /Tx /DV (Call 010-2000-0004)",
                  "/FT /Tx /V (Rich) /RV (<body><p>Call 010-2000-0005</p></body>)", "/FT /Tx /TU (Hint: call 010-2000-0006)", "/FT /Ch /Ff 131072 /Opt 101 0 R"]
        fields = [f.replace("/FT", "/T (%s) /FT" % "abcdefg"[i]) for i, f in enumerate(fields)]
        more = ["<< /Length 18 >>\nstream\nCall 010-2000-0003\nendstream", "[(Choice) [(1) (Call 010-2000-0007)]]"]
        for name in ("form", "form_value", "form_default", "form_tooltip", "form_option"):
            make_pdf(work / (name + ".pdf"), fields=fields, more=more)
        make_pdf(work / "names_300.pdf", marks=[", ".join(n + " 이력서" for n in many)], notes=[roster(many)])
        make_pdf(work / "same_name.pdf", marks=[label(NAMES[0]), label(NAMES[0])])
        make_pdf(work / "cells.pdf", cells(120))
        for name in ("odd_mark", "odd_mark_strict"):                                           # a number sign between the halves is no mark of the search
            make_pdf(work / (name + ".pdf"), "BT /F1 12 Tf 40 700 Td (Other 900101 # 1234567 end) Tj ET")
        for name in ("low_strict", "low_chosen"):                                              # the slash makes the second number a low-confidence find
            make_pdf(work / (name + ".pdf"), "BT /F1 12 Tf 40 700 Td (Resident no. 900101-1234568, other 900101 / 1234567 end) Tj ET")
        make_pdf(work / "clean.pdf", "BT /F1 12 Tf 40 700 Td (Resident no. 900101-1234568 tel 010-1111-2222, invoice 2026-0412-1234567, sum 1,234,567) Tj ET")
        make_pdf(work / "company.pdf", "BT /F1 12 Tf 40 700 Td (Corporate registration 110111-1234567, tel 010-1111-2222) Tj ET")
        make_pdf(work / "layer_name.pdf", info="/Info << /Custom (x) >>", notes=["/Contents (See the file) /NM (900101-1234568)"])
        jobs = [
            lambda: case("bookmarks", ["--pii", "name", "--sanitize", "hits", *box], 0, NAMES),
            lambda: case("comments", ["--pii", "name", "--sanitize", "hits", *box], 0, NAMES),
            lambda: case("subject", ["--pii", "phone", "--sanitize", "hits", *box], 0, ["010-7777-8888"], ["See the file"]),
            lambda: case("subject_name", ["--pii", "name", "--sanitize", "hits", *box], 0, [NAMES[1]], ["See the file"]),
            lambda: case("rich_text", ["--pii", "phone", "--sanitize", "hits", *box], 0, ["010-77", "77-8888"], ["See the file"]),
            lambda: case("names_300", ["--pii", "name", "--sanitize", "hits", *box], 0, many),
            lambda: unticked("same_name"),
            lambda: form("form"),
            lambda: form("form_value", "form:a"),
            lambda: form("form_default", "form-default:"),
            lambda: form("form_tooltip", "form-tooltip:"),
            lambda: form("form_option", "form-option:"),
            lambda: case("cells", ["--pii", "rrn,phone", *box], 0, ["234568"], ["900101"], second=0),
            lambda: case("odd_mark", ["--pii", "rrn,phone", *box], 0, second=1, page=1),
            lambda: case("odd_mark_strict", ["--pii", "rrn,phone", "--strict", *box], 5, second=1),
            lambda: case("low_strict", ["--pii", "rrn", "--strict"], 5, ["234568"], ["1234567"], second=0),
            lambda: case("low_chosen", ["--pii", "rrn", "--strict", "--accept", "high,medium"], 0, ["234568"], ["1234567"], second=0),
            lambda: case("clean", ["--pii", "rrn,phone", "--strict"], 0, ["234568", "1111-2222"], second=0),
            lambda: case("company", ["--pii", "rrn,phone"], 0, ["1111-2222"], second=0),
            lambda: case("layer_name", ["--pii", "rrn", *box], 0, second=1),
            # a masked resident number keeps its date and the digit after it
            *[lambda n=n, g=g, u=u: spacing(n, spaced(SPACED, g, u), "9001011") for n, g, u in (
                ("spaced_0", 0, ()), ("spaced_2", 2, ()), ("spaced_4", 4, ()), ("spaced_9", 9, ()), ("spaced_boxes", 20, ()), ("uneven_1.8", 1.8, UNEVEN), ("uneven_2", 2, UNEVEN),
                ("uneven_3", 3, [2 * u for u in UNEVEN]))],
            *[lambda n=n, g=g, u=u: spacing(n, spaced(ROWS, g, u), "9001011" + "1" + "12" + "3" + "9001011" + "02" + "7") for n, g, u in (
                ("rows_0", 0, ()), ("rows_2", 2, ()), ("rows_4", 4, ()), ("rows_9", 9, ()), ("rows_uneven", 1.8, UNEVEN))],
            lambda: spacing("spaced_figures", spaced(FIGURES, 4), re.sub(r"\D", "", "".join(FIGURES))),
        ]
        with ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda j: j(), jobs):
                failed += bool(bad)
                print("%-14s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
