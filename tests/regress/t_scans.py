#!/usr/bin/env python3
"""t_scans.py: scanned documents are read by the built-in engine, whole, and what is found in them is removed for good (1.1).

    python3 tests/regress/t_scans.py --exe build/out/release/Meok.exe [--cli build/out/release/meok-cli.exe] [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

The pages are pictures (tests/regress/data): a letter, tables, copies of identity cards under a red seal, a form that lies askew, a letter that lies on its side and a few narrow rows, with their text
in scans.json. Every name and number in them is made up. The cases of the command line read them, remove what is found and read the result again; the cases of the window press the one button
that reads the whole document, stop it, change the document under it, open another one, and save the redacted file. --runner: a command in front of the program (`wine` on Linux).
windows_reader runs only when --only names it: few machines have Windows' Korean recogniser.
Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import json
import random
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

DATA = Path(__file__).resolve().parent / "data"
SCANS = json.loads((DATA / "scans.json").read_text("utf-8"))
ALL = ["letter", "table", "card", "form_tilted", "letter_turned", "table_fax"]
# "name@ppi": the same picture on a page of another size. A telephone makes a page of one point for each pixel, and a card photographed from near is all large print.
SIZES = ["letter@72", "letter@48", "letter@800", "card_close@200", "card_close@72", "card_close@12", "form_tilted@72", "noise"]
NOISE = {"w": 1654, "h": 2339, "dpi": 200, "items": [], "filter": "FlateDecode", "colour": "DeviceGray", "bits": 8}      # nothing but dirt: it must not hold up the rest
BAND = {"w": 60, "h": 32, "dpi": 200, "items": [], "filter": "FlateDecode", "colour": "DeviceGray", "bits": 8, "data": bytes([150]) * 1920}      # a coloured band: a picture that says nothing
TEXT_NUMBER = "900101-1234568"                                      # made up, on the pages that have real text


def scan(name):
    name, _, ppi = name.lstrip("+").partition("@")
    if name in ("noise", "band", "faint"):
        return {"noise": NOISE, "band": BAND, "faint": faint()}[name]
    return {**SCANS[name], **({"dpi": float(ppi)} if ppi else {})}


def faint():
    """What a copy of a card looks like that is too faint to be read: rows of small strokes, 14 levels darker than the paper."""
    w, h = 680, 428
    px = bytearray(b"\xf5" * (w * h))
    r = random.Random(3)
    for y in range(60, 400, 60):
        for x in range(40, 600, 18):
            for _ in range(3):
                x0, y0, down = x + r.randrange(10), y + r.randrange(16), r.random() < 0.5
                for k in range(12):
                    for d in range(2):
                        px[(y0 + (k if down else d)) * w + x0 + (d if down else k)] = 0xE7
    return {**BAND, "w": w, "h": h, "data": bytes(px), "colour": "DeviceGray", "bits": 8}


def make_pdf(path: Path, pages):
    """pages: names of scans, lines of text ("=..." one page of Helvetica), or "+name": a typed page with the picture pasted into it, 85 mm wide."""
    objs = [b"", b"", b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    kids = []

    def add(b):
        objs.append(b)
        return len(objs)

    def stream(d, data):
        return add(b"<< " + d + b" /Length %d >>\nstream\n" % len(data) + data + b"\nendstream")

    for p in pages:
        if p.startswith("="):
            c = stream(b"", ("BT /F1 12 Tf 40 700 Td (%s) Tj ET" % p[1:]).encode())
            kids.append(add(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % c))
            continue
        s = scan(p)
        w, h = s["w"] * 72.0 / s["dpi"], s["h"] * 72.0 / s["dpi"]
        parms = b"/DecodeParms << /K -1 /Columns %d /Rows %d /BlackIs1 %s >>" % (s["w"], s["h"], b"true" if s["black1"] else b"false") if s["filter"] == "CCITTFaxDecode" else b""
        im = stream(b"/Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /%s /BitsPerComponent %d /Filter /%s " % (s["w"], s["h"], s["colour"].encode(), s["bits"], s["filter"].encode()) + parms,
                    (DATA / s["file"]).read_bytes() if "file" in s else zlib.compress(s["data"]) if "data" in s else zlib.compress(random.Random(5).randbytes(s["w"] * s["h"]), 1))
        c = b"q %.3f 0 0 %.3f 0 0 cm /I Do Q" % (w, h)
        if p.startswith("+"):
            c = b"q 241 0 0 %.3f 300 400 cm /I Do Q BT /F1 12 Tf 40 780 Td 16 TL " % (241 * h / w)
            c += b"".join(b"(%s) Tj T* " % t.encode() for t in ["Resident %s end" % TEXT_NUMBER, "Order 010-1234-56789 is not a telephone number"] + ["Line %d of an ordinary typed letter about nothing" % n for n in range(1, 9)]) + b"ET"
            w, h = 595, 842
        c = stream(b"", c)
        kids.append(add(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %.3f %.3f] /Resources << /Font << /F1 3 0 R >> /XObject << /I %d 0 R >> >> /Contents %d 0 R >>" % (w, h, im, c)))
    objs[0] = b"<< /Type /Catalog /Pages 2 0 R >>"
    objs[1] = b"<< /Type /Pages /Count %d /Kids [%s] >>" % (len(kids), b" ".join(b"%d 0 R" % k for k in kids))
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n" % n + o + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    path.write_bytes(out)


def flat(s):
    return re.sub(r"\s", "", s or "")


class Case:
    def __init__(self, a, name, pages):
        self.a, self.name, self.bad, self.pages = a, name, [], pages
        self.d = a.work / name
        self.d.mkdir(parents=True)
        make_pdf(self.d / "in.pdf", pages)

    def want(self, ok, text):
        if not ok:
            self.bad.append(text)
        return ok

    def cli(self, *args, status=0):
        r = subprocess.run(self.a.run + [str(self.a.cli), *args], cwd=self.d, stdin=subprocess.DEVNULL, capture_output=True, timeout=170)
        try:
            j = json.loads(r.stdout.decode("utf-8", "replace"))
        except ValueError:
            j = {}
        left = ["%s page %s %s" % (f.get("check"), f.get("page"), f.get("message")) for f in ((j.get("verification") or {}).get("findings") or []) if f.get("severity") == "fail"]
        self.want(r.returncode == status and j, "%s: exit status %d, not %d: %s" % (args[0], r.returncode, status, (json.dumps(j.get("error"), ensure_ascii=False) if j else r.stderr.decode("utf-8", "replace"))[:300] + " ".join(left[:6])))
        return j

    def window(self, script, timeout=170):
        """Runs the script; the states it dumped, by name."""
        (self.d / "script.txt").write_text("settings-set SaveNoticeShown 1\nopen in.pdf\nwait-idle 20000\n" + script + "quit\n", encoding="utf-8")
        r = subprocess.run(self.a.run + [str(self.a.exe), "--selftest-ui", "script.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"], cwd=self.d, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        res = self.d / "out" / "result.json"
        self.want(r.returncode == 0, "the window ended with status %d: %s" % (r.returncode, (res.read_text("utf-8") if res.exists() else r.stderr.decode("utf-8", "replace"))[:400]))
        return {p.stem: json.loads(p.read_text("utf-8"))["redact"] for p in (self.d / "out").glob("*.json") if p.name not in ("result.json", "final-state.json")}

    def truth(self, kind):
        """(page from 1, text) of every item of this kind on the scans of the document."""
        return [(n, t) for n, p in enumerate(self.pages, 1) if not p.startswith("=") for k, t in scan(p)["items"] if k == kind]

    def share(self, what, have, total, least):
        self.want(total and have >= least * total, "%s: %d of %d, at least %d %% are expected" % (what, have, total, round(least * 100)))

    def readable(self, name):
        """The file read once more, page by page, by both ways: its text and what the engine sees in the pictures."""
        j = self.cli("ocr", name, "--force")
        return {p["page"]: flat("".join(r["text"] for r in p.get("readings", []))) for p in j.get("pages", [])}

    def gone(self, name):
        seen = self.readable(name)
        self.want(len(seen) == len(self.pages), "%d of %d pages of the result were read" % (len(seen), len(self.pages)))
        rrn, phone, names = self.truth("rrn"), self.truth("phone"), self.truth("name")
        left = ["%s on page %d" % (t[-6:], n) for n, t in rrn if t[-6:] in seen.get(n, "")] + ["%s on page %d" % (t, n) for n, t in phone if flat(t) in seen.get(n, "")]
        self.want(not left, "still readable: " + ", ".join(left[:6]))
        self.share("names gone", sum(t not in seen.get(n, "") for n, t in names), len(names), 0.95)
        self.share("first six digits left to read", sum(t[:6] in seen.get(n, "") for n, t in rrn), len(rrn), 0.85)


WAIT = "pii-wait-ocr 150000\nwait-idle 20000\nsleep 200\n"
READ = "pii-button ocr\n" + WAIT
SCAN = "cmd CmdPiiScan\nsleep 200\nwait-idle 20000\nsleep 200\n"
APPLY = "cmd CmdRedactApply\nsleep 300\nred-confirm-set target out.pdf\nred-confirm ok\nwait-file out.pdf 120000\nwait-idle 60000\nsleep 700\n"
codes = lambda p: [w["code"] for w in p["warnings"]]


def scan_finds(c):
    """pii-scan --ocr lists nearly everything that is on the scans, and says which pages are scans."""
    j = c.cli("pii-scan", "in.pdf", "--ocr", "--types", "name,rrn,phone")
    seen = {}
    for h in j.get("items", []):
        seen[h["page"]] = seen.get(h["page"], "") + "|" + flat(h.get("text")) + "|" + flat(h.get("normalized"))
    digits = {n: re.sub(r"[^\d|]", "", t) for n, t in seen.items()}
    for kind, least in (("rrn", 0.97), ("phone", 0.97), ("name", 0.93)):
        t = c.truth(kind)
        c.share(kind + " found", sum((flat(x) in seen.get(n, "")) or (kind != "name" and re.sub(r"\D", "", x) in digits.get(n, "")) for n, x in t), len(t), least)
    c.want("SCANNED_PAGE" in [w.get("code") for w in j.get("warnings", [])], "the warning about scanned pages is missing")


def windows_reader(c):
    """Windows' own Korean recogniser alone, where it is installed (Settings > Time & language; on a test machine: Language.OCR~~~ko-KR). It reads less than the built-in engine; it is the second look."""
    p = c.cli("ocr", "--probe")
    if not c.want("ko" in (p.get("languages") or ""), "no Korean recogniser on this PC: %s" % (p.get("languages") or p.get("why"))):
        return
    j = c.cli("ocr", "in.pdf", "--force", "--engine", "windows", "--words")
    b = c.cli("ocr", "in.pdf", "--force", "--engine", "builtin", "--words")
    words = lambda q: [w for r in q.get("readings", []) for w in r.get("words_detail", [])]
    same = near = 0
    for q, o in zip(j.get("pages", []), b.get("pages", [])):                              # what both read stands where the other one says
        if o.get("turn"):
            continue
        for x0, y0, x1, y1, t in words(q):
            d = [abs(x0 - w[0]) + abs(y0 - w[1]) + abs(x1 - w[2]) + abs(y1 - w[3]) for w in words(o) if w[4] == t]
            if len(t) >= 4 and d:
                same += 1
                near += min(d) < 12
                if min(d) >= 12:
                    print("  page %d: %s is %.1f pt away from %s" % (q["page"], t, min(d), [round(v) for v in (x0, y0, x1, y1)]), flush=True)
    print("  words read alike: %d, in the same place: %d" % (same, near), flush=True)
    c.share("words in the same place", near, same, 0.95)
    by = {r.get("by") for q in j.get("pages", []) for r in q.get("readings", [])}
    c.want(by == {"windows"}, "read by " + ", ".join(sorted(map(str, by))))
    seen = {q["page"]: flat("".join(r["text"] for r in q.get("readings", []))) for q in j.get("pages", [])}
    for kind, least in (("rrn", 0.5), ("phone", 0.5), ("name", 0.5)):
        t = c.truth(kind)
        n = sum(flat(x) in seen.get(n, "") for n, x in t)
        print("  read by Windows: %s %d of %d" % (kind, n, len(t)), flush=True)
        c.share(kind + " read", n, len(t), least)


def redact_gone(c):
    """redact --auto --ocr: what was found cannot be read in the result, by the verifier or by a second reading of its pictures."""
    j = c.cli("redact", "in.pdf", "-o", "out.pdf", "--auto", "--ocr")
    v = (j.get("save") or {}).get("verify") or {}
    c.want(v.get("passed"), "the verifier did not pass")
    if (c.d / "out.pdf").exists():
        c.gone("out.pdf")


def stays_small(c):
    """A redacted photograph stays a photograph: JPEG pictures are JPEG in the result too, and the file does not grow (they were stored without compression loss, three times the size)."""
    c.cli("redact", "in.pdf", "-o", "out.pdf", "--auto", "--ocr")
    if c.bad:
        return
    a, b = ((c.d / n).read_bytes() for n in ("in.pdf", "out.pdf"))
    c.want(b.count(b"/DCTDecode") == a.count(b"/DCTDecode") == len(c.pages), "%d JPEG pictures before, %d after" % (a.count(b"/DCTDecode"), b.count(b"/DCTDecode")))
    c.want(len(b) < 1.15 * len(a), "%d bytes before, %d after" % (len(a), len(b)))


def second_look(c):
    """The picture is read again when the numbers beside it are gone, and may be read better then: what the check finds there is marked as well, and the file is saved. The rows hold every number twice.
    The third number is what one row is read as, with spaces instead of dashes: the check takes that for the number, so the place must be found and marked."""
    for n, least in (("010-1234-0013", 2), ("010-1234-0019", 2), ("010-1234-0913", 1)):
        j = c.cli("redact", "in.pdf", "-o", n + ".pdf", "--text", n, "--ocr")
        m = j.get("marks") or {}
        c.want(m.get("text", 0) + m.get("second_reading", 0) >= least and ((j.get("save") or {}).get("verify") or {}).get("passed"), "%s: %s" % (n, m))
        c.want(len(j.get("redaction_again", [])) == bool(m.get("second_reading")), "%s: %d repeated redactions" % (n, len(j.get("redaction_again", []))))
        c.want(not c.bad and n not in c.readable(n + ".pdf").get(1, n), n + " is still readable")


def window_whole(c):
    """One press reads every scanned page; ticks stay as they were set; the saved file holds none of it."""
    phones = [x for _, x in c.truth("phone")]
    st = c.window(SCAN + "pii-row 1\nsleep 100\ndump-state before\n" + READ + "dump-state read\n"
                  + "find %s\nwait-idle 30000\nsleep 300\nassert-find-count %d\nkey Esc\n" % (phones[0], phones.count(phones[0])) + APPLY + "dump-state saved\n")
    if c.bad:
        return
    scans = [n for n, p in enumerate(c.pages, 1) if not p.startswith("=")]
    b, r, s = st["before"]["panel"], st["read"]["panel"], st["saved"]
    c.want(codes(b) == ["SCANNED_PAGE"] and b["hits"] == 1 and b["selected"] == 0, "before the reading: warnings %s, %d found, %d ticked" % (codes(b), b["hits"], b["selected"]))
    c.want(r["ocr"]["read"] == len(scans) and r["ocr"]["failed"] == 0 and r["ocr_pages"] == scans and not r["ocr_busy"], "read: %s, pages %s" % (r["ocr"], r["ocr_pages"]))
    c.want("SCANNED_PAGE" not in codes(r) and "SCANNED_PAGE_OCR" in codes(r), "after the reading: warnings %s" % codes(r))
    c.want(r["hits"] - r["selected"] >= 1 and r["hits"] > 60, "%d found, %d ticked: the tick that was cleared by hand came back" % (r["hits"], r["selected"]))
    c.want(s["dialog"]["passed"] is True and s["dialog"]["banner"] == "pictures", "the result says %r, passed %r" % (s["dialog"]["banner"], s["dialog"]["passed"]))
    c.gone("out.pdf")
    c.want(TEXT_NUMBER in flat("".join(p.get("text", "") for p in c.cli("text", "out.pdf", "--normalized").get("pages", []))) or TEXT_NUMBER.encode() in b"".join(streams(c.d / "out.pdf")),
           "the number that was unticked by hand was removed")


def streams(path: Path):
    data, at = path.read_bytes(), 0
    yield data
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        try:
            yield zlib.decompressobj().decompress(data[at:].lstrip(b"\r\n"))
        except zlib.error:
            pass


def window_stop(c):
    """Esc stops; what was read is kept and searched, the other pages are named, and a second press reads only those."""
    st = c.window("cmd CmdReadScans\npii-wait-ocr 150000 2\ncmd CmdRedactApply\nsleep 100\ndump-state running\nkey Esc\npii-wait-ocr 30000\nwait-idle 20000\nsleep 200\ndump-state stopped\n" + READ + "dump-state again\n")
    if c.bad:
        return
    r, p, q, n = st["running"], st["stopped"]["panel"], st["again"]["panel"], len(c.pages)
    c.want(r["panel"]["ocr_busy"] and not r["panel"]["apply_enabled"] and r["dialog"]["state"] == 0, "while it reads: busy %s, apply %s, dialog %s" % (r["panel"]["ocr_busy"], r["panel"]["apply_enabled"], r["dialog"]["state"]))
    k = len(p["ocr_pages"])
    c.want(p["ocr"]["stopped"] and 2 <= k < n and p["hits"] > 0, "stopped: %s, pages %s, %d found" % (p["ocr"], p["ocr_pages"], p["hits"]))
    c.want("SCANNED_PAGE" in codes(p) and "SCANNED_PAGE_OCR" in codes(p), "stopped: warnings %s" % codes(p))
    c.want(q["ocr"]["to_read"] == n - k and len(q["ocr_pages"]) == n and "SCANNED_PAGE" not in codes(q), "again: %s, pages %s, warnings %s" % (q["ocr"], q["ocr_pages"], codes(q)))


def window_edit(c):
    """A note that is set while the pages are read, and one after it, cost nothing of what was read."""
    note = "cmd CmdNote\nclick-pt 1 200 200\nsleep 200\ntype \"seen\"\nkey Esc\nsleep 300\n"
    st = c.window("cmd CmdReadScans\npii-wait-ocr 150000 1\n" + note + "pii-wait-ocr 150000\nwait-idle 20000\nsleep 200\ndump-state read\n" + note + SCAN + "dump-state after\n")
    if c.bad:
        return
    r, p = st["read"]["panel"], st["after"]["panel"]
    c.want(r["ocr"]["read"] == len(c.pages) and not r["ocr"]["changed"] and len(r["ocr_pages"]) == len(c.pages), "with a note in between: %s, pages %s" % (r["ocr"], r["ocr_pages"]))
    c.want(len(p["ocr_pages"]) == len(c.pages) and p["hits"] == r["hits"], "after another note: pages %s, %d found, not %d" % (p["ocr_pages"], p["hits"], r["hits"]))


def window_closed(c):
    """1.1: the panel is closed while the pages are read: the reading stops and the panel stays closed (the search that followed opened it again)."""
    st = c.window("cmd CmdReadScans\npii-wait-ocr 150000 1\npii-button close\ndump-state closed\nsleep 3000\nwait-idle 20000\nsleep 300\ndump-state later\n")
    if c.bad:
        return
    c.want(not st["closed"]["panel"]["visible"] and not st["later"]["panel"]["visible"], "the panel is open: %s, then %s" % (st["closed"]["panel"]["visible"], st["later"]["panel"]["visible"]))
    c.want(not st["later"]["panel"]["ocr_busy"], "the pages are still read")


def window_change(c):
    """1.1: a stamp on a page that was read: the page is read again by itself, the list is made again, and what had been unticked stays unticked. Apply waits for that."""
    st = c.window(SCAN + READ + "pii-row 3\nsleep 100\ndump-state read\nred-test-leak 1 \"Tel 010-7777-5678\"\ncmd CmdRedactApply\n" + WAIT + "dump-state after\n")
    if c.bad:
        return
    r, p, x = st["read"]["panel"], st["after"]["panel"], st["after"]
    off = lambda q: sorted((h["text"], h["page"]) for h in q["rows"] if h.get("kind") == "hit" and not h["checked"])
    c.want(p["hits"] == r["hits"] + 1 and p["selected"] == r["selected"] + 1, "%d found and %d ticked, then %d and %d" % (r["hits"], r["selected"], p["hits"], p["selected"]))
    c.want(len(off(r)) == 1 and off(p) == off(r), "unticked: %s, then %s" % (off(r), off(p)))
    c.want(len(p["ocr_pages"]) == len(c.pages) and codes(p) == codes(r), "read: %s, warnings %s" % (p["ocr_pages"], codes(p)))
    c.want(not x["applying"] and not x["dialog"]["title"] and x["waited"] == 1, "Apply did not wait for the new list")


def window_other(c):
    """Another document is opened, and then the window is closed, while the pages are read."""
    make_pdf(c.d / "other.pdf", ["card", "=Resident %s end" % TEXT_NUMBER])
    st = c.window("cmd CmdReadScans\npii-wait-ocr 150000 1\nopen other.pdf\nwait-idle 30000\nsleep 500\ndump-state other\ncmd CmdReadScans\n" + WAIT + "dump-state read\nopen in.pdf\nwait-idle 30000\ncmd CmdReadScans\npii-wait-ocr 150000 1\n")
    if c.bad:
        return
    o, r = st["other"]["panel"], st["read"]["panel"]
    c.want(not o["ocr_busy"] and o["hits"] == 0 and not o["ocr_pages"], "the other document: busy %s, %d found, pages %s" % (o["ocr_busy"], o["hits"], o["ocr_pages"]))
    c.want(r["ocr_pages"] == [1] and r["ocr"]["total"] == 2 and r["ocr"]["read"] == 1, "the other document, read: %s, pages %s" % (r["ocr"], r["ocr_pages"]))


def reaches(places, page, box):
    """Does what is marked reach over all of the box, from its first letter to its last? Asked every point along its middle line; three points at either end belong to the edge."""
    x0, y0, x1, y1 = box
    y, x, end = (y0 + y1) / 2, min(x0 + 3, (x0 + x1) / 2), max(x1 - 3, (x0 + x1) / 2)
    while x <= end:
        if not any(p == page and a <= x <= c and b <= y <= d for p, a, b, c, d in places):
            return False
        x += 1
    return True


def window_fix(c):
    """"Mark all remaining" on scanned pages: what a (made-up) report calls still readable is read again and marked where it stands. The redaction is undone first, so that it is there."""
    report = {"schema": 1, "result": "fail", "passed": False, "checks": [{"id": "V10", "state": "fail"}],
              "findings": [{"check": "V10", "severity": "fail", "page": n, "message": "still readable", "message_ko": "still readable"} for n in range(1, len(c.pages) + 1)]}
    (c.d / "report.json").write_text(json.dumps(report), encoding="utf-8")
    st = c.window("red-hold-save 1\n" + SCAN + READ + "dump-state read\ncmd CmdRedactApply\nsleep 300\nred-confirm-set target out.pdf\nred-confirm ok\nsleep 1000\nwait-idle 100000\nsleep 300\ndump-state applied\n"
                  "cmd CmdUndo\nwait-idle 30000\nsleep 300\nvd-feed report.json\nsleep 200\nvd-click fix\nsleep 500\nwait-idle 100000\nsleep 500\ndump-state fixed\n")
    if c.bad:
        return
    r, p, f = st["read"], st["applied"], st["fixed"]
    n = r["panel"]["selected"]
    c.want(p["redacted_unsaved"] and p["warning_codes"] == ["SCANNED_PAGE_OCR"], "after the redaction: unsaved %s, warnings %s" % (p["redacted_unsaved"], p["warning_codes"]))
    # Two readers that disagree about a number give two findings in one place, and one mark covers both: what counts is that every place is covered again, whole.
    ticked = [(h["page"], h["box"], h["text"]) for h in r["panel"]["rows"] if h.get("kind") == "hit" and h["checked"]]
    double = [i for i, (p, b, _) in enumerate(ticked) if any(k != i and reaches([(q, *d)], p, b) and (k < i or not reaches([(p, *b)], q, d)) for k, (q, d, _) in enumerate(ticked))]
    left = [(p, t, [round(x) for x in b]) for p, b, t in ticked if not reaches(f["fix_at"], p, b)]
    print("  %d places ticked, %d of them lie in the place of another; %d marked again" % (n, len(double), f["fix_marks"]))
    c.want(len(ticked) == n and not left, "%d of %d ticked places are listed; not covered again: %s" % (len(ticked), n, left))
    c.want(f["fixes"] == 1 and n > 60 and f["fix_marks"] == len(f["fix_at"]) >= n - len(double), "%d places marked again, %d before, %d of them in the place of another" % (f["fix_marks"], n, len(double)))
    c.want(f["apply_ok"] == 1 and f["confirm_counts"]["raster"] == 0 and f["warning_codes"] == ["SCANNED_PAGE_OCR"], "the second redaction: %s, warnings %s" % (f["last_apply"], f["warning_codes"]))


def window_none(c):
    """A document without scans: nothing to read, the ordinary search follows."""
    st = c.window("cmd CmdReadScans\n" + WAIT + "dump-state read\n")
    if c.bad:
        return
    p = st["read"]["panel"]
    c.want(p["ocr"]["to_read"] == 0 and p["ocr"]["seen"] == 3 and p["hits"] == 3 and not codes(p), "%s, %d found, warnings %s" % (p["ocr"], p["hits"], codes(p)))


def pasted(c):
    """A typed letter with a copy of an identity card in it: a warning before it is read, and then the card is searched too. A picture without text raises no warning once it was read."""
    w = lambda j: [(x["code"], x["page"]) for x in j.get("warnings", [])]
    j = c.cli("pii-scan", "in.pdf", "--types", "name,rrn,phone")
    c.want(w(j) == [("PICTURE_PAGE", 1), ("PICTURE_PAGE", 2)] and len(j.get("items", [])) == 2, "before: %s, %d found" % (w(j), len(j.get("items", []))))
    j = c.cli("pii-scan", "in.pdf", "--types", "name,rrn,phone", "--ocr")
    have = [(h["page"], flat(h.get("text"))) for h in j.get("items", [])]
    c.want(w(j) == [("SCANNED_PAGE", 1)], "after: warnings %s" % w(j))
    c.want(sorted(t for n, t in have if t == TEXT_NUMBER) == [TEXT_NUMBER] * 2 and all(x in have for x in c.truth("rrn") + c.truth("name")), "after: found %s" % have)
    j = c.cli("redact", "in.pdf", "-o", "out.pdf", "--auto", "--ocr")
    v = (j.get("save") or {}).get("verify") or {}
    c.want(v.get("passed") and v.get("n_picture_pages") == 1, "the verifier: passed %s, %s pages with pictures" % (v.get("passed"), v.get("n_picture_pages")))
    seen = c.readable("out.pdf")
    c.want(all(t[-6:] not in seen.get(n, "") for n, t in c.truth("rrn")), "the number on the card is still readable")
    c.want(all("Line8of" in flat(p.get("text")) and TEXT_NUMBER[-6:] not in flat(p.get("text")) for p in c.cli("text", "out.pdf").get("pages", [])), "the typed text was not redacted as it should")


def pasted_faint(c):
    """A picture that cannot be read is not a picture without text: the warning stays after it was read, and the saved file is not called free of personal data."""
    j = c.cli("pii-scan", "in.pdf", "--types", "name,rrn,phone", "--ocr")
    have = [(x["code"], x["page"]) for x in j.get("warnings", [])]
    c.want(have == [("SCANNED_PAGE", 1)], "warnings %s" % have)
    j = c.cli("redact", "in.pdf", "-o", "out.pdf", "--auto", "--ocr")
    v = (j.get("save") or {}).get("verify") or {}
    c.want(v.get("passed") and v.get("n_picture_pages") == 1, "the verifier: passed %s, %s pages with pictures" % (v.get("passed"), v.get("n_picture_pages")))


def window_pasted(c):
    st = c.window(SCAN + "dump-state before\n" + READ + "dump-state read\n" + APPLY + "dump-state saved\n")
    if c.bad:
        return
    b, r, d, card = st["before"]["panel"], st["read"]["panel"], st["saved"]["dialog"], c.pages[0] != "+band"
    c.want(codes(b) == ["PICTURE_PAGE"] and b["hits"] == 2, "before: warnings %s, %d found" % (codes(b), b["hits"]))
    c.want(codes(r) == (["SCANNED_PAGE_OCR"] if card else []) and r["hits"] >= 2 + 2 * card, "after: warnings %s, %d found" % (codes(r), r["hits"]))
    c.want(d["passed"] is True and d["banner"] == ("pictures" if card else "pass"), "the result says %r, passed %r" % (d["banner"], d["passed"]))


TEXT = "=Resident %s end" % TEXT_NUMBER
# name: (case, pages)
CASES = {
    "scan_finds": (scan_finds, ALL),
    "redact_gone": (redact_gone, ALL),
    "sizes_find": (scan_finds, SIZES),
    "sizes_gone": (redact_gone, SIZES),
    "stays_small": (stays_small, ["card", "card_close", "table"]),
    "second_look": (second_look, ["rows"]),
    "window_whole": (window_whole, [TEXT] + ALL),
    "window_stop": (window_stop, ["letter", "table", "form_tilted", "card", "letter", "table_fax", "letter", "card"]),
    "window_edit": (window_edit, ["letter", "card", "letter", "table_fax"]),
    "window_closed": (window_closed, ["letter", "table", "letter", "card"]),
    "window_change": (window_change, ["letter", "card"]),
    "window_other": (window_other, ["letter", "table", "letter", "table_fax"]),
    "window_fix": (window_fix, ["letter", "form_tilted", "table"]),
    "pasted": (pasted, ["+card_close", "+band"]),
    "pasted_faint": (pasted_faint, ["+faint", "+band"]),
    "window_pasted": (window_pasted, ["+card_close", "+band"]),
    "window_band": (window_pasted, ["+band", "+band"]),
    "window_none": (window_none, [TEXT, TEXT, TEXT]),
    "windows_reader": (windows_reader, ALL),
}


def run_case(a, name):
    fn, pages = CASES[name]
    c = Case(a, name, pages)
    try:
        fn(c)
    except subprocess.TimeoutExpired:
        c.bad.append("the program did not end in time")
    except (KeyError, IndexError, TypeError) as e:
        c.bad.append("an answer without %r" % (e,))
    return name, c.bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--cli")
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only")
    a = ap.parse_args()
    a.exe = Path(a.exe).resolve()
    a.cli = Path(a.cli).resolve() if a.cli else a.exe.with_name("meok-cli.exe")
    a.run = shlex.split(a.runner)
    keep, a.work = a.keep or a.work, Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-scans-"))
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as ex:                  # each case reads with several threads already
            for name, bad in ex.map(lambda n: run_case(a, n), a.only.split(",") if a.only else [n for n in CASES if n != "windows_reader"]):
                failed += bool(bad)
                print("%-24s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)), flush=True)
    finally:
        if not keep:
            shutil.rmtree(a.work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
