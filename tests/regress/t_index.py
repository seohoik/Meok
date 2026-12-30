#!/usr/bin/env python3
"""t_index.py: the folder search (1.2). It finds what Ctrl+F finds, in every file of a folder; it notices what is new, changed, moved or gone; a file that hangs or cannot be read costs itself and nothing
else, and is named; and nothing of what the documents say can be read in the files of the index.

    python3 tests/regress/t_index.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

--runner: a command in front of the program (`wine` on Linux). Every name and number is made up. Standard library only. Exit status 0: every case passed."""
import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from t_redact_neighbours import pdf, tu                                         # noqa: E402
from t_scans import SCANS, make_pdf as scans                                    # noqa: E402

RRN, OTHER, PHONE, NAME = "900101-1234568", "850505-2345671", "010-2345-6789", "한겨울"


def korean(path: Path, *pages, outside=None):
    """Pages of lines of any text, in a font without glyphs of its own; outside: objects behind them that the catalogue does not know (outlines, a comment ...)."""
    cm, enc = tu("".join("".join(p) for p in pages) or " ")
    body = ["BT /K 12 Tf 60 780 Td " + " 0 -24 Td ".join(enc(r) + " Tj" for r in p) + " ET" for p in pages]
    n = 3 + 2 * len(pages)
    pdf(path, body, [("", cm.encode()), *(outside or [])], "/K << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode %d 0 R >>" % n)
    return n + 1


class Case:
    def __init__(self, a, name):
        self.a, self.bad = a, []
        self.d = a.work / name
        self.docs = self.d / "docs"
        self.docs.mkdir(parents=True)
        for p in (self.d, self.docs):
            p.chmod(0o777)

    def want(self, ok, text):
        if not ok:
            self.bad.append(text)
        return ok

    def cli(self, *args, status=0, timeout=170):
        r = subprocess.run(self.a.run + [str(self.a.exe), *args], cwd=self.d, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        try:
            j = json.loads(r.stdout.decode("utf-8", "replace"))
        except ValueError:
            j = {}
        self.want(r.returncode == status and j, "%s: exit status %d, not %d: %s %s" % (" ".join(args[:3]), r.returncode, status, json.dumps(j.get("error"), ensure_ascii=False), r.stderr.decode("utf-8", "replace")[-200:]))
        return j

    def ix(self, *args, **kw):
        return self.cli("index", *args, "--dir", "ix", **kw)

    def begin(self, *more):
        self.ix("add", "docs", *more)
        return self.update()

    def update(self, *more, **kw):
        j = self.ix("update", "--files", *more, **kw)
        return {**{k: j.get(k) for k in ("found", "added", "changed", "moved", "removed", "failed", "files", "pages", "unreadable_pages")},
                "states": {k: v for k, v in (j.get("states") or {}).items() if v}, "why": {Path(f["file"].replace("\\", "/")).name: f["reason"] for f in j.get("not_whole", [])}, "all": j}

    def find(self, query, **kw):
        """name of the file -> pages"""
        j = self.ix("search", query, **kw)
        self.last = {h["file"].replace("\\", "/").rsplit("/", 1)[-1]: h for h in j.get("hits", [])}
        self.want(j.get("unread", 0) == 0, "%s: %s texts could not be read back" % (query, j.get("unread")))
        return {k: h["hit_pages"] for k, h in self.last.items()}

    def finds(self, query, want):
        got = self.find(query)
        self.want(got == want, "%s: %s, not %s" % (query, got, want))


def same_as_find(c):
    """A word is found where Ctrl+F finds it: across lines, in any width and case, in the right pages."""
    korean(c.docs / "a.pdf", ["갑 제1조 (목적) 이 계약은 용역의 범위와", "대금 지급을 정한다. ABC Company"], ["손해배상", "연락처 " + PHONE], ["끝"])
    korean(c.docs / "b.pdf", ["손해", "배상은 따로 정한다. abc company"], ["용역 대금"])
    korean(c.docs / "용역 보고서.pdf", ["아무 말도 없다"])
    u = c.begin()
    c.want((u["added"], u["failed"], u["pages"]) == (3, 0, 6), "the update says %s" % u)
    c.finds("손해배상", {"a.pdf": [2], "b.pdf": [1]})                              # broken over two lines in b.pdf
    c.finds("ABC COMPANY", {"a.pdf": [1], "b.pdf": [1]})
    c.finds("ＡＢＣ", {"a.pdf": [1], "b.pdf": [1]})
    c.finds("용역 대금", {"a.pdf": [1], "b.pdf": [2]})                             # two words, anywhere in the file
    c.finds('"용역 대금"', {"b.pdf": [2]})                                        # the phrase
    c.finds("용역 보고서", {"용역 보고서.pdf": []})                                    # the name of the file
    c.finds("용역 말도", {"용역 보고서.pdf": [1]})                                     # one word in the name, one in the text
    c.finds("01023456789", {"a.pdf": [2]})
    c.want(c.last.get("a.pdf", {}).get("text") == PHONE, "the number is shown as %r" % c.last.get("a.pdf", {}).get("text"))
    c.finds("없는말", {})
    c.finds("역", {"a.pdf": [1], "b.pdf": [2], "용역 보고서.pdf": []})                 # one character
    c.ix("search", " ", status=1)
    c.ix("search", " ".join("abcdefghijklmnopqrstuvwxyz"), status=1)
    for word in ("대금", "계약", "정한다", "c", "의 범", "끝"):
        want = {}
        for f in ("a.pdf", "b.pdf", "용역 보고서.pdf"):
            pages = sorted({i["page"] for i in c.cli("text", "docs/" + f, "--displayed", "--no-alt", "--summary", "--find", word)["find"]["items"]})
            if pages:
                want[f] = pages
        c.finds('"%s"' % word, want)


def outside_the_pages(c):
    """Bookmarks, comments, form fields and the title are found, and said to be no text of the page."""
    n = 6                                                                         # one page: objects 1 to 4, the character table 5, then these
    objs = ["<< /Type /Outlines /First 7 0 R /Last 7 0 R /Count 1 >>", "<< /Title <%s> /Parent 6 0 R /Dest [3 0 R /Fit] >>" % ("\ufeff" + "부록 목차").encode("utf-16-be").hex(),
            "<< /Type /Annot /Subtype /Text /Rect [10 10 30 30] /Contents <%s> >>" % ("\ufeff" + "검토 의견 " + RRN).encode("utf-16-be").hex(), "<< /Title <%s> /Producer (Quite Another) >>" % ("\ufeff" + "표준 계약서").encode("utf-16-be").hex()]
    f = c.docs / "a.pdf"
    korean(f, ["본문"], outside=objs)
    b = f.read_bytes().replace(b"/Type /Catalog", b"/Type /Catalog /Outlines %d 0 R" % n).replace(b"/Type /Page /Parent", b"/Type /Page /Annots [8 0 R] /Parent").replace(b"/Root 1 0 R", b"/Root 1 0 R /Info 9 0 R")
    f.write_bytes(b)                                                              # the table of places is wrong now: Meok repairs that
    c.begin()
    for q, page in (("부록 목차", 0), ("표준 계약서", 0), ("검토 의견", 1)):
        c.finds(q, {"a.pdf": [page] if page else []})
        c.want((c.last.get("a.pdf") or {}).get("aside") is True, "%s: taken for text of the page" % q)
    c.finds(RRN, {"a.pdf": [1]})
    c.finds("Quite", {})                                                          # which program made the file


def forms(c):
    """A filled form and a text box: found as text of the page, and a number in them is counted once."""
    font = "<< /Font << /Helv << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>"
    look = lambda text: ("/Type /XObject /Subtype /Form /BBox [0 0 200 16] /Resources " + font, ("BT /Helv 10 Tf 2 4 Td (%s) Tj ET" % text).encode())
    objs = ["<< /Type /Annot /Subtype /Widget /FT /Tx /T (number) /V (%s) /Rect [40 100 240 116] /F 4 /DA (/Helv 10 Tf 0 g) /AP << /N 7 0 R >> >>" % RRN, None, look(RRN),
            "<< /Type /Annot /Subtype /FreeText /Contents (call %s) /Rect [40 140 240 156] /F 4 /DA (/Helv 10 Tf 0 g) /AP << /N 9 0 R >> >>" % PHONE, look("call " + PHONE)]
    del objs[1]
    f = c.docs / "a.pdf"
    pdf(f, ["BT /F1 12 Tf 60 700 Td (Applicant 010-9999-8888) Tj ET"], [("", b""), *objs])
    f.write_bytes(f.read_bytes().replace(b"/Type /Catalog", b"/Type /Catalog /AcroForm << /Fields [6 0 R] /DR %s /DA (/Helv 0 Tf 0 g) >>" % font.encode()).replace(b"/Type /Page /Parent", b"/Type /Page /Annots [6 0 R 8 0 R] /Parent"))
    c.begin()
    c.finds(RRN, {"a.pdf": [1]})
    h = c.last.get("a.pdf", {})
    c.want((h.get("rrn"), h.get("phone"), h.get("hits"), h.get("aside")) == (1, 2, 1, False), "%s numbers, %s telephones, %s hits, aside %s" % (h.get("rrn"), h.get("phone"), h.get("hits"), h.get("aside")))
    c.finds("call", {"a.pdf": [1]})
    c.want(c.last.get("a.pdf", {}).get("comment_pages") == [], "a text box is on the page")
    c.want(len(c.cli("text", "docs/a.pdf", "--displayed", "--no-alt", "--find", "call")["find"]["items"]) == 1, "Ctrl+F does not find the text box")


def numbers(c):
    """A resident registration number is found when it is typed whole; what a mask hides of it is not in the index, and no part of the index can be read."""
    korean(c.docs / "a.pdf", ["성명: %s  주민등록번호: %s" % (NAME, RRN), "전화 " + PHONE], ["둘째 쪽 " + RRN.replace("-", " - ")])
    korean(c.docs / "b.pdf", ["주민등록번호 " + OTHER])
    c.begin()
    for q in (RRN, RRN.replace("-", ""), RRN + " 전화"):
        c.finds(q, {"a.pdf": [1, 2] if "전화" not in q else [1, 2]})
    c.finds(RRN, {"a.pdf": [1, 2]})
    h = c.last.get("a.pdf", {})
    c.want("900101-1******" in h.get("context", "") and "234568" not in json.dumps(h, ensure_ascii=False).replace(RRN, ""), "the line shows %r" % h.get("context"))
    c.want(h.get("text") == RRN, "to look for in the document: %r" % h.get("text"))
    c.want((h.get("rrn"), h.get("phone")) == (2, 1), "counted %s numbers and %s telephones" % (h.get("rrn"), h.get("phone")))
    c.finds("900101-1", {"a.pdf": [1, 2]})
    c.finds("234568", {})                                                         # the hidden part alone: not known to the index
    c.finds("900101-1234567", {})
    raw = {p.name: p.read_bytes() for p in (c.d / "ix").iterdir()}
    for what in (RRN, RRN.replace("-", ""), PHONE, NAME, "주민등록번호", "a.pdf", str(c.docs.name) + "\\"):
        for enc in ("utf-8", "utf-16-le"):
            for name, b in raw.items():
                c.want(what.encode(enc) not in b, "%s can be read in %s" % (what, name))
    c.want(set(raw) == {"key.dat", "catalog.dat", "text-1.dat", "lock"}, "files of the index: %s" % sorted(raw))
    c.want(len(zlib.compress(raw["text-1.dat"], 9)) >= len(raw["text-1.dat"]), "the texts are not encrypted")


def follows(c):
    """New, changed, moved and vanished files; what has not changed is not read again."""
    for i in range(6):
        korean(c.docs / ("%d.pdf" % i), ["문서 번호 %d 하나" % i])
    (c.docs / "하위").mkdir()
    (c.docs / "하위").chmod(0o777)
    c.begin()
    u = c.update()
    c.want((u["found"], u["added"], u["changed"], u["moved"], u["removed"]) == (6, 0, 0, 0, 0), "nothing has changed, and it says %s" % u)
    korean(c.docs / "0.pdf", ["아주 다른 글"])
    os.utime(c.docs / "0.pdf", (time.time() - 5000, time.time() - 5000))
    (c.docs / "1.pdf").rename(c.docs / "하위" / "옮긴 문서.pdf")
    (c.docs / "2.pdf").unlink()
    korean(c.docs / "7.pdf", ["새 문서"])
    u = c.update()
    c.want((u["found"], u["added"], u["changed"], u["moved"], u["removed"]) == (6, 1, 1, 1, 1), "one of each, and it says %s" % u)
    c.finds("번호 하나", {**{"%d.pdf" % i: [1] for i in (3, 4, 5)}, "옮긴 문서.pdf": [1]})
    c.finds("다른", {"0.pdf": [1]})
    korean(c.docs / "3.pdf", ["셋은 이제 다르다"])                                    # one file alone, as after a save in the window
    korean(c.docs / "4.pdf", ["넷도 이제 다르다"])
    u = c.update("--file", "docs/3.pdf")
    c.want((u["changed"], u["files"]) == (1, 6), "one file: %s" % u)
    c.finds("이제", {"3.pdf": [1]})
    (c.docs / "4.pdf").unlink()
    c.want(c.update("--file", "docs/4.pdf")["removed"] == 1, "a file that is gone stays")
    u = c.update("--file", "ix/nowhere.pdf")
    c.want((u["added"], u["changed"], u["removed"]) == (0, 0, 0), "a file of no folder: %s" % u)


def folders(c):
    """Folders in folders, folders that are taken out, one that is not there for a while, hidden ones."""
    for n in ("ga", "ga/sub", "na", "na/.git"):
        (c.docs / n).mkdir()
        (c.docs / n).chmod(0o777)
        korean(c.docs / n / "x.pdf", ["글 " + n.replace("/", " ")])
    if os.name == "nt":
        subprocess.run(["attrib", "+h", str(c.docs / "na" / ".git")], check=True)
    c.want(c.ix("add", "docs/ga/sub")["result"] == "added", "add")
    c.want(c.ix("add", "docs/ga")["result"] == "added" and len(c.ix("status")["folders"]) == 1, "a folder takes in the one that lies in it")
    c.want(c.ix("add", "docs/ga/sub")["result"] == "covered", "a folder in a folder")
    c.want(c.ix("add", "docs/ga")["result"] == "known", "the same folder")
    c.ix("add", "docs/nowhere", status=2)
    c.ix("add", "docs/na/")
    u = c.update()
    c.want(u["files"] == 3 and u["all"]["folders_not_entered"] == 1, "3 files and a hidden folder: %s" % u)
    (c.docs / "na").rename(c.docs / "away")                                       # a drive that is not plugged in
    u = c.update()
    c.want(u["files"] == 3 and [f["missing"] for f in u["all"]["folders"]] == [False, True], "the folder is not there: %s" % u)
    c.finds("na", {"x.pdf": [1]})
    (c.docs / "away").rename(c.docs / "na")
    u = c.update()
    c.want(u["files"] == 3 and u["added"] == 0 and not any(f["missing"] for f in u["all"]["folders"]), "it is back: %s" % u)
    before = (c.d / "ix" / "text-1.dat").read_bytes()
    j = c.ix("remove", "docs/ga")
    after = (c.d / "ix" / "text-1.dat").read_bytes()
    c.want(j["forgotten"] == 2 and j["files"] == 1, "taken out: %s" % j)
    kept = [before[i:i + 16] for i in range(0, len(before) - 16, 16) if before[i:i + 16] in after and before[i:i + 16] != bytes(16)]
    c.want(0 < len(kept) * 16 <= len(before) * 0.45, "%d of %d bytes of the texts are still there" % (len(kept) * 16, len(before)))
    c.finds("ga", {})
    c.ix("remove", "docs/ga", status=1)
    c.ix("clear")
    c.want(not (c.d / "ix").exists(), "cleared, and there is still %s" % [p.name for p in (c.d / "ix").glob("*")])
    c.ix("status", status=2)
    c.ix("update", status=2)


def cannot_be_read(c):
    """Every file is accounted for: locked, damaged, no PDF at all, empty, a picture."""
    korean(c.docs / "plain.pdf", ["보통 문서"])
    korean(c.d / "open.pdf", ["잠긴 문서"])
    c.cli("encrypt", "open.pdf", "-o", "docs/locked.pdf", "--user-pw", "secret", "--owner-pw", "other")
    (c.docs / "text.pdf").write_bytes(b"this is no PDF")
    (c.docs / "empty.pdf").write_bytes(b"")
    (c.docs / "broken.pdf").write_bytes(b"%PDF-1.7\n1 0 obj << /Type /Catalog >> garbage")
    scans(c.docs / "scan.pdf", ["=A typed page", "letter"])
    (c.docs / "other.txt").write_text("보통 문서")
    u = c.begin()
    c.want(u["states"] == {"indexed": 1, "needs-ocr": 1, "locked": 1, "failed": 3} and u["found"] == 6, "%s" % u)
    c.want(u["why"] == {"locked.pdf": "PASSWORD_REQUIRED", "text.pdf": "NOT_PDF", "empty.pdf": "NOT_PDF", "broken.pdf": "DAMAGED", "scan.pdf": ""}, "reasons: %s" % u["why"])
    c.finds("문서", {"plain.pdf": [1]})
    c.finds("typed", {"scan.pdf": [1]})
    c.finds("locked", {"locked.pdf": []})                                         # its name at least
    u = c.update()
    c.want((u["added"], u["changed"]) == (0, 0), "they are read again and again: %s" % u)


def pictures(c):
    """Pages that are pictures are read when the folder asks for it."""
    scans(c.docs / "scan.pdf", ["=A typed page", "letter"])
    c.begin()
    word = next(i for i in SCANS["letter"]["items"])
    c.finds("typed", {"scan.pdf": [1]})
    text = word["text"] if isinstance(word, dict) else word[1] if isinstance(word, (list, tuple)) else word
    c.finds('"%s"' % text, {})
    c.want(c.ix("add", "docs", "--ocr")["result"] == "known", "the folder is known")
    u = c.update()
    c.want(u["states"] == {"indexed": 1} and u["all"]["unreadable_pages"] == 0, "%s" % u)
    got = c.find('"%s"' % text)
    c.want(got == {"scan.pdf": [2]}, "%s is not found on the scan: %s" % (text, got))
    u = c.update()
    c.want((u["added"], u["changed"]) == (0, 0), "the pictures are read again: %s" % u)


def slow_page(c):
    """A page that takes for ever is left out and said to be, the pages before and behind it are found."""
    korean(c.docs / "good.pdf", ["좋은 문서"])
    page = "BT /F1 12 Tf 60 700 Td (%s) Tj ET"
    heavy = page % "never" + " q 0.9 0 0 0.9 0 0 cm /X Do Q"
    form = lambda k: ("/Type /XObject /Subtype /Form /BBox [0 0 600 800] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> /XObject << /X %d 0 R >> >>" % (k + 1), b"/X Do " * 40)
    n = 3 + 2 * 4
    last = ("/Type /XObject /Subtype /Form /BBox [0 0 600 800] /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> >>", b"BT /F1 1 Tf 10 10 Td (abcdefghij) Tj ET " * 20)
    f = c.docs / "heavy.pdf"
    pdf(f, [page % "first page", heavy, page % "third page", page % "fourth page"], [form(n), form(n + 1), form(n + 2), form(n + 3), last])
    b = f.read_bytes().replace(b"/Contents 6 0 R", b"/Contents 6 0 R /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica >> >> /XObject << /X %d 0 R >> >>" % n, 1)
    f.write_bytes(b.replace(b"/Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >> >> >> /Contents 6 0 R", b"/Contents 6 0 R"))
    c.ix("add", "docs")
    t = time.time()
    u = c.update("--page-ms", "2500")
    c.want(time.time() - t < 60, "it took %d s" % (time.time() - t))
    c.want(u["why"] in ({"heavy.pdf": "TIMEOUT"}, {"heavy.pdf": "CRASHED"}) and u["unreadable_pages"] == 1 and u["states"] == {"indexed": 2}, "%s" % u)
    c.finds("page", {"heavy.pdf": [1, 3, 4]})
    c.finds("좋은", {"good.pdf": [1]})


def interrupted(c):
    """Stopped at any moment, or with a damaged file, the index opens again and the next update makes it whole."""
    for i in range(60):
        korean(c.docs / ("%02d.pdf" % i), *[["쪽 %d 문서 %d 가나다라" % (p, i)] for p in range(6)])
    c.ix("add", "docs")
    ran = 0
    for wait in (0.8, 1.2, 1.6, 2.2):
        p = subprocess.Popen(c.a.run + [str(c.a.exe), "index", "update", "--jobs", "1", "--dir", "ix"], cwd=c.d, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        time.sleep(wait)
        if os.name == "nt":
            subprocess.run(["taskkill", "/f", "/pid", str(p.pid)], capture_output=True)
        else:
            p.kill()                                                              # under Wine this may end the starter only: then the index is busy, which is looked at as well
        p.wait()
        ran += 1
    t = time.time()
    while time.time() - t < 60 and subprocess.run(c.a.run + [str(c.a.exe), "index", "update", "--file", "x.pdf", "--dir", "ix"], cwd=c.d, stdin=subprocess.DEVNULL, capture_output=True).returncode:
        time.sleep(0.5)
    u = c.update()
    c.want(u["files"] == 60 and u["states"] == {"indexed": 60}, "after %d stops: %s" % (ran, u))
    c.want(len(c.find("가나다라")) == 60, "found in %d files" % len(c.last))
    cat, txt = c.d / "ix" / "catalog.dat", c.d / "ix" / "text-1.dat"
    whole, texts = cat.read_bytes(), txt.read_bytes()
    for name, b in (("a tail is missing", whole[:-37]), ("a tail of noise", whole + os.urandom(500)), ("half of it is missing", whole[:len(whole) // 2]), ("a byte in the middle", whole[:len(whole) // 3] + b"\xff" + whole[len(whole) // 3 + 1:])):
        cat.write_bytes(b)
        c.ix("search", "가나다라")
        u = c.update()
        c.want(u["files"] == 60 and u["states"] == {"indexed": 60} and len(c.find("가나다라")) == 60, "%s: %s" % (name, u))
        cat.write_bytes(whole)
        txt.write_bytes(texts)
    txt.write_bytes(texts[:len(texts) // 2] + bytes(64) + texts[len(texts) // 2 + 64:])
    n = c.ix("search", "가나다라").get("unread")
    c.want(n in (1, 2), "a damaged text: %s files are said not to be readable" % n)
    c.update("--retry")
    c.want(len(c.find("가나다라")) == 60, "a damaged text is not mended")
    key = c.d / "ix" / "key.dat"
    k = key.read_bytes()
    key.write_bytes(k[:-20] + bytes([k[-20] ^ 1]) + k[-19:])
    c.want(c.ix("status", status=2).get("error", {}).get("code") == "INDEX_FOREIGN", "a key of another computer")
    key.write_bytes(b"nonsense")
    c.want(c.ix("status", status=2).get("error", {}).get("code") == "INDEX_DAMAGED", "a key that is none")
    c.ix("clear")
    c.want(not (c.d / "ix").exists(), "it cannot be cleared")


def one_at_a_time(c):
    """Two programs do not change the index at once; one may look while the other writes. The update waits if the other one was there first (--wait)."""
    for i in range(150):
        korean(c.docs / ("%03d.pdf" % i), *[["쪽 %d 문서 %d 가나다라" % (p, i)] for p in range(8)])
    c.ix("add", "docs")
    p = subprocess.Popen(c.a.run + [str(c.a.exe), "index", "update", "--wait", "--jobs", "1", "--dir", "ix"], cwd=c.d, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    busy, seen = 0, []
    while p.poll() is None:
        r = subprocess.run(c.a.run + [str(c.a.exe), "index", "remove", "nothing", "--dir", "ix"], cwd=c.d, stdin=subprocess.DEVNULL, capture_output=True)
        busy += b"INDEX_BUSY" in r.stdout
        j = c.ix("search", "가나다라")
        seen.append(j.get("found"))
        c.want(j.get("unread") == 0, "looking while it is written: %s" % j.get("unread"))
    c.want(p.returncode == 0, "the update ended with %s" % p.returncode)
    c.want(busy > 0 or len(seen) < 2, "nobody was told that the index is in use")
    c.want(seen == sorted(seen), "files come and go: %s" % seen)
    c.want(len(c.find("가나다라")) == 150, "found %d" % len(c.last))


CASES = [same_as_find, outside_the_pages, forms, numbers, follows, folders, cannot_be_read, pictures, slow_page, interrupted, one_at_a_time]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True, type=Path)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work", type=Path)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    a.exe, a.run = a.exe.resolve(), shlex.split(a.runner)
    work = a.work or Path(tempfile.mkdtemp(prefix="meok-index-"))
    a.work = Path(tempfile.mkdtemp(prefix="ix-", dir=work))
    a.work.chmod(0o777)
    only = [n for n in a.only.split(",") if n]
    todo = [f for f in CASES if not only or f.__name__ in only]

    def one(f):
        c = Case(a, f.__name__)
        t = time.time()
        try:
            f(c)
        except Exception as e:                                                    # noqa: BLE001: a case that breaks down is a case that failed
            c.bad.append("%s: %s" % (type(e).__name__, e))
        return f.__name__, c.bad, time.time() - t

    failed = 0
    try:
        with ThreadPoolExecutor(max_workers=2) as ex:
            for name, bad, t in ex.map(one, todo):
                failed += bool(bad)
                print("%-18s %s" % (name, "ok (%.1f s)" % t if not bad else "FAILED: " + "; ".join(bad[:8])), flush=True)
    finally:
        if not a.keep and not a.work.parent == work or not a.keep and not only:
            shutil.rmtree(a.work, ignore_errors=True)
    return 1 if failed or not todo else 0


if __name__ == "__main__":
    sys.exit(main())
