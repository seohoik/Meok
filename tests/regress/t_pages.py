#!/usr/bin/env python3
"""t_pages.py: what page work leaves behind and what it takes along (1.1.0). A page that is taken out leaves nothing in the file: not its text, its pictures, its comments, the values and the signatures of its
fields, whatever way led to them, and what belongs to the other pages stays. Pages of another file bring their comments, and their layers as they were. A comment with a new text does not keep the old one. A word
that is a word of the PDF format too can be removed from the text. And long documents take a time that grows with their length.

    python3 tests/regress/t_pages.py --exe build/out/release/meok-cli.exe [--runner CMD] [--work DIR] [--keep] [--only CASE[,CASE]]

--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import json
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

FONT = "/F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"


class Pdf:
    """Objects by name: "@name" in a text becomes the reference to the object of that name. The catalog is @cat, the page tree @tree, the pages @p1, @p2 ..."""

    def __init__(self):
        self.o, self.kids, self.cat, self.tree, self.trailer = {}, [], "", "", ""

    def put(self, name, text, data=None):
        self.o[name] = (text, data.encode("latin-1") if isinstance(data, str) else data)

    def page(self, content, more="", res="", mark=None):
        n = len(self.kids) + 1
        self.put("c%d" % n, "", content)
        self.put("p%d" % n, "<< /Type /Page /Parent @tree /MediaBox [0 0 400 300] %s /Contents @c%d %s >>" % ("/Resources << /Font << %s >> %s >>" % (FONT, res) if res is not None else "", n, more))
        self.kids.append("@p%d" % n)

    def save(self, path):
        self.put("cat", "<< /Type /Catalog /Pages @tree %s >>" % self.cat)
        self.put("tree", "<< /Type /Pages /Count %d /Kids [%s] %s >>" % (len(self.kids), " ".join(self.kids), self.tree))
        num = {k: i for i, k in enumerate(self.o, 1)}
        ref = lambda t: re.sub(r"@(\w+)", lambda m: "%d 0 R" % num[m[1]], t).encode("latin-1")
        out, off, at = [b"%PDF-1.7\n"], [], 9
        for k, (text, data) in self.o.items():
            off.append(at)
            out.append(b"%d 0 obj\n" % num[k] + (ref(text) if data is None else b"<< %s /Length %d >>\nstream\n%s\nendstream" % (ref(text), len(data), data)) + b"\nendobj\n")
            at += len(out[-1])
        out.append(b"xref\n0 %d\n0000000000 65535 f \n" % (len(off) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off))
        out.append(b"trailer\n<< /Size %d /Root %d 0 R %s >>\nstartxref\n%d\n%%%%EOF\n" % (len(off) + 1, num["cat"], ref(self.trailer), at))
        Path(path).write_bytes(b"".join(out))


def everything(path):
    """All bytes of a file, the packed streams unpacked as well"""
    data = Path(path).read_bytes()
    parts, at = [data], 0
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        while data[at:at + 1] in (b"\r", b"\n"):
            at += 1
        try:
            parts.append(zlib.decompressobj().decompress(memoryview(data)[at:]))
        except zlib.error:
            pass
    return b"\n".join(parts).decode("latin-1")


def dark(png, x, y):
    """Whether the pixel of a picture that `render` wrote is dark (8 bits a channel, not interlaced)"""
    d = Path(png).read_bytes()
    w, ch, i, z = int.from_bytes(d[16:20], "big"), {0: 1, 2: 3, 4: 2, 6: 4}[d[25]], 8, b""
    while i < len(d):
        n = int.from_bytes(d[i:i + 4], "big")
        if d[i + 4:i + 8] == b"IDAT":
            z += d[i + 8:i + 8 + n]
        i += n + 12
    raw, row, size = zlib.decompress(z), bytearray(w * ch), w * ch
    for r in range(y + 1):
        f, line = raw[r * (size + 1)], bytearray(raw[r * (size + 1) + 1:(r + 1) * (size + 1)])
        for k in range(size):
            a, b, c = line[k - ch] if k >= ch else 0, row[k], row[k - ch] if k >= ch else 0
            p = a + b - c
            pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
            line[k] = (line[k] + (0, a, b, (a + b) // 2, a if pa <= pb and pa <= pc else b if pb <= pc else c)[f]) & 255
        row = line
    return row[x * ch] < 128


def text(s, y=240):
    return "BT /F1 12 Tf 40 %d Td (%s) Tj ET" % (y, s)


def three(first="", second="", third="", res2=""):
    """Three pages; the second one is the one that goes. Everything in it that must not stay has a word with SECRET."""
    d = Pdf()
    d.page(text("first page"), first)
    d.page(text("SECRETPAGE"), second, res2)
    d.page(text("third page"), third)
    return d


FIELD = "<< /Type /Annot /Subtype /Widget /FT /Tx /T (SECRETFIELD) /V (SECRETVALUE) /Rect [40 40 200 60] /P @p2 >>"
GO2, GO3 = "<< /S /GoTo /D [@p2 /FitH 222] >>", "<< /S /GoTo /D [@p3 /FitH 333] >>"
URI = "<< /S /URI /URI (https://example.com/stays) >>"
BUTTON = "/Annots [<< /Type /Annot /Subtype /Widget /FT /Btn /Ff 65536 /T (knob%s) /Rect [40 100 90 120] /P @p1 %s >>]"


def ways():
    """name: (document, texts that must still be there). In every one something on a page that stays, or in the catalog, leads to page 2."""
    d = three("/AA << /O %s /C %s >>" % (GO2, GO3))
    yield "page_action", d, ["/FitH 333"]
    d = three("/Annots [@k1]", "/Annots [@f]")
    d.put("f", FIELD)
    d.put("k1", "<< /Type /Annot /Subtype /Widget /FT /Btn /Ff 65536 /T (knob) /Rect [40 100 90 120] /P @p1 /A << /S /GoTo /D [@p2 /FitH 222] /Next [%s << /S /ResetForm /Fields [@f] >> %s] >> >>" % (GO3, URI))
    d.cat = "/AcroForm << /Fields [@k1 @f] >>"
    yield "action_chain", d, ["/FitH 333", "example.com/stays", "(knob)"]
    d = three("/Annots [@k1]", "/Annots [@f]")
    d.put("f", FIELD)
    d.put("k1", "<< /Type /Annot /Subtype /Widget /FT /Btn /Ff 65536 /T (knob) /Rect [40 100 90 120] /P @p1 /AA << /U << /S /Hide /T [@f @k1] /H true >> /D << /S /ResetForm /Fields [@f @k1] >> >> >>")
    d.cat = "/AcroForm << /Fields [@k1 @f] >>"
    yield "field_action", d, ["(knob)", "/Hide", "/ResetForm"]
    d = three()
    d.cat = "/OpenAction %s /AA << /WC %s >>" % (GO2, GO2)
    yield "catalog", d, []
    d = three("/Annots [<< /Type /Annot /Subtype /Link /Rect [0 0 9 9] /Dest (there) >> << /Type /Annot /Subtype /Link /Rect [0 0 9 9] /Dest (gone) >>]")
    d.cat = "/Names << /Dests << /Names [(gone) [@p2 /FitH 222] (there) << /D [@p3 /FitH 333] >>] >> /Pages << /Names [(one) @p1 (two) @p2] >> >>"
    yield "names", d, []
    d = three("/DPart @dp1", "/DPart @dp2", "/DPart @dp3")
    for i in (1, 2, 3):
        d.put("dp%d" % i, "<< /Type /DPart /Parent @dps /Start @p%d >>" % i)
    d.put("dps", "<< /Type /DPart /Parent @dpr /DParts [[@dp1 @dp2 @dp3]] >>")
    d.put("dpr", "<< /Type /DPartRoot /DPartRootNode @dps >>")
    d.cat = "/DPartRoot @dpr"
    yield "print_parts", d, []
    d = three("/Annots [@pop]", "/Annots [@note]")
    d.put("note", "<< /Type /Annot /Subtype /Text /Contents (SECRETNOTE) /Rect [40 40 60 60] /Popup @pop /P @p2 >>")
    d.put("pop", "<< /Type /Annot /Subtype /Popup /Parent @note /Rect [60 60 200 200] >>")
    yield "comment_window", d, []
    d = three("/StructParents 0 /Annots [<< /Type /Annot /Subtype /Link /Rect [0 0 9 9] /A << /S /GoTo /D [@p3 /FitH 333] /SD [@el /FitH 222] >> >>]", "/StructParents 1")
    d.put("root", "<< /Type /StructTreeRoot /K [@el] >>")
    d.put("el", "<< /Type /StructElem /S /P /P @root /Pg @p2 /K 0 /ActualText (SECRETELEMENT) >>")
    d.cat = "/StructTreeRoot @root /MarkInfo << /Marked true >>"
    yield "structure", d, ["/FitH 333"]
    d = Pdf()
    d.page("/Im1 Do " + text("first page"), res=None)
    d.page("/Im2 Do " + text("SECRETPAGE"), res=None)
    d.page("/Im1 Do " + text("third page"), res=None)
    for i, w in ((1, "PICTUREOFONE"), (2, "SECRETPICTURE")):
        d.put("im%d" % i, "/Type /XObject /Subtype /Image /Width 2 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceGray /Name /%s" % w, "\0\xff")
    d.tree = "/Resources << /Font << %s >> /XObject << /Im1 @im1 /Im2 @im2 >> >>" % FONT
    yield "shared_pictures", d, ["PICTUREOFONE"]
    d = three("/Annots [@k1]", "/Annots [@sig]")
    d.put("k1", "<< /Type /Annot /Subtype /Widget /FT /Tx /T (kept) /V (keptvalue) /Rect [40 40 200 60] /P @p1 >>")
    d.put("sig", "<< /Type /Annot /Subtype /Widget /FT /Sig /T (SECRETSIGN) /V @sv /Rect [40 40 200 60] /P @p2 >>")
    d.put("sv", "<< /Type /Sig /Filter /Adobe.PPKLite /SubFilter /adbe.pkcs7.detached /Name (SECRETSIGNER) /Contents <00> /ByteRange [0 0 0 0] /Reference [<< /TransformMethod /FieldMDP /Data @cat >>] >>")
    d.cat = "/AcroForm << /Fields [@k1 @sig] /CO [@sig @k1] >> /Perms << /UR3 @sv >>"
    yield "signature", d, ["keptvalue"]
    d = three("/MK_Own << /See [@p2 @p3 @c2] /Page @p2 >> /PieceInfo << /MK_App << /Private << /Was @an >> >> >>", "/Annots [@an]", "/MK_Own << /Mine (OWNOFTHREE) >>")
    d.put("an", "<< /Type /Annot /Subtype /Square /Contents (SECRETNOTE) /Rect [40 40 60 60] >>")
    yield "unknown_ways", d, ["OWNOFTHREE", "/See["]                       # keys that nobody has heard of: the last check finds what they lead to


def layered(cfg, content="/OC /L1 BDC 0 0 200 100 re f EMC /OC /L2 BDC 200 0 200 100 re f EMC ", more=""):
    """One page with two layers, a black box in each: the left one is off, the right one is on"""
    d = Pdf()
    d.page(content + text("layers"), more, "/Properties << /L1 @l1 /L2 @l2 >>")
    d.put("l1", "<< /Type /OCG /Name (Draft) >>")
    d.put("l2", "<< /Type /OCG /Name (Final) >>")
    d.cat = "/OCProperties << /OCGs [@l1 @l2] /D << %s >> >>" % cfg
    return d


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-pages-"))
    work.mkdir(parents=True, exist_ok=True)

    def cli(*args):
        try:
            r = subprocess.run(shlex.split(a.runner) + [str(Path(a.exe).resolve()), *args], cwd=work, stdin=subprocess.DEVNULL, capture_output=True, timeout=60)
        except subprocess.TimeoutExpired:
            return -1, {"error": "no answer in a minute"}
        try:
            return r.returncode, json.loads(r.stdout.decode("utf-8", "replace"))
        except ValueError:
            return r.returncode, {}

    def run(bad, *args):
        rc, doc = cli(*args)
        if rc or not doc:
            e = doc.get("error", "no answer")
            bad.append("%s: exit status %d %s" % (args[0], rc, "%s: %s" % (e.get("code"), str(e.get("message"))[:160]) if isinstance(e, dict) else e))
        return doc

    def look(bad, name, gone=("SECRET", "/FitH 222"), there=()):
        try:
            c = everything(work / name)
        except OSError:
            return bad.append(name + " is not there")
        for w in gone:
            if w in c:
                at = c.index(w)
                bad.append("%s is still in %s: %r" % (w, name, c[max(0, at - 40):at + 30]))
        bad += ["%s is gone from %s" % (w, name) for w in there if w not in c]

    def removed(name, d, there):
        """Page 2 taken out by `pages`, and a part of the file that has only page 1 by `split`"""
        bad = []
        d.save(work / (name + ".pdf"))
        run(bad, "pages", name + ".pdf", "--delete", "2", "-o", name + ".out.pdf")
        look(bad, name + ".out.pdf", there=["first page", "third page", *there])
        run(bad, "split", name + ".pdf", "--every", "1", "--pattern", name + ".%d.pdf")
        look(bad, name + ".1.pdf", gone=("SECRET", "/FitH 222", "/FitH 333", "third page"), there=["first page"])
        return name, bad

    def shown(bad, what, name, page, want=(False, True)):
        """What the boxes of a page of layered() look like, left and right"""
        run(bad, "render", name, "--page", str(page), "--dpi", "72", "-o", "%s.%d.png" % (name, page))
        try:
            got = (dark(work / ("%s.%d.png" % (name, page)), 100, 250), dark(work / ("%s.%d.png" % (name, page)), 300, 250))
        except OSError:
            return
        if got != want:
            bad.append("%s: left and right box visible %s, not %s" % (what, got, want))

    def layers():
        """A layer that is off in the file that a page comes from is off in the result too, whatever way that file says it and whether or not the file that it goes into has layers of its own."""
        bad, d = [], three()
        d.save(work / "plain.pdf")
        layered("/OFF [@l1] /Order [@l1 @l2]").save(work / "off.pdf")
        layered("/BaseState /OFF /ON [@l2]").save(work / "base_off.pdf")
        d = layered("/OFF [@l1]")
        d.put("l1", "<< /Type /OCG /Name (Draft) /Intent /Design >>")
        d.cat = d.cat.replace("/D <<", "/D << /Intent /Design")
        d.put("l2", "<< /Type /OCG /Name (Final) /Intent /Design >>")
        d.save(work / "design.pdf")
        d = layered("/OFF [@l1]", "", "/Annots [<< /Type /Annot /Subtype /Widget /FT /Tx /T (s) /Rect [0 0 200 100] /OC @l1 /AP << /N @ap >> /F 4 >> << /Type /Annot /Subtype /Square /Rect [200 0 400 100] /OC @l2 /AP << /N @a2 >> /F 4 >>]")
        for k in ("ap", "a2"):
            d.put(k, "/Type /XObject /Subtype /Form /BBox [0 0 200 100]", "0 0 200 100 re f")
        d.save(work / "annots.pdf")
        for name, args, pages in (("l1", ("plain.pdf", "off.pdf"), (4,)), ("l2", ("off.pdf", "base_off.pdf", "design.pdf"), (1, 2, 3)), ("l3", ("base_off.pdf", "off.pdf", "plain.pdf", "design.pdf"), (1, 2, 6)),
                                  ("l4", ("design.pdf", "off.pdf"), (1, 2)), ("l5", ("plain.pdf", "annots.pdf"), (4,)), ("l6", ("off.pdf", "off.pdf"), (1, 2))):
            run(bad, "merge", "-o", name + ".pdf", *args)
            for p in pages:
                shown(bad, " + ".join(args) + ", page %d" % p, name + ".pdf", p)
        run(bad, "pages", "plain.pdf", "--insert", "off.pdf@2", "-o", "l7.pdf")
        shown(bad, "inserted", "l7.pdf", 2)
        run(bad, "flatten", "annots.pdf", "-o", "l8.pdf")
        shown(bad, "flattened", "l8.pdf", 1)
        return "layers", bad

    def flatten():
        """Two annotations that are no objects of their own, and a page that was flattened before: every picture keeps its place."""
        bad = []
        box = "<< /Type /Annot /Subtype /Square /Rect [%d 0 %d 100] /F 4 /AP << /N @%s >> >>"
        d = layered("", "", "/Annots [%s %s]" % (box % (0, 200, "white"), box % (200, 400, "black")))
        d.put("white", "/Type /XObject /Subtype /Form /BBox [0 0 200 100]", "1 g 0 0 200 100 re f")
        d.put("black", "/Type /XObject /Subtype /Form /BBox [0 0 200 100]", "0 g 0 0 200 100 re f")
        d.save(work / "direct.pdf")
        run(bad, "flatten", "direct.pdf", "-o", "f1.pdf")
        shown(bad, "two annotations", "f1.pdf", 1)
        d = layered("", "/Annot5 Do ", "/Annots [@an]")                         # the annotation is object 5
        d.o["p1"] = (d.o["p1"][0].replace("/Properties", "/XObject << /Annot5 @black >> /Properties"), None)
        d.put("an", box % (0, 200, "white"))
        d.put("white", "/Type /XObject /Subtype /Form /BBox [0 0 200 100]", "1 g 0 0 200 100 re f")
        d.put("black", "/Type /XObject /Subtype /Form /BBox [200 0 400 100]", "0 g 200 0 200 100 re f")
        d.save(work / "again.pdf")
        run(bad, "flatten", "again.pdf", "-o", "f2.pdf")
        shown(bad, "flattened before", "f2.pdf", 1)
        return "flatten", bad

    def comments():
        """Comments of an added page are comments in the result, with their window, their formatted text and the comment that they answer; their scripts and links are not taken along."""
        bad = []
        three().save(work / "to.pdf")
        d = Pdf()
        d.page(text("commented"), "/Annots [@note @pop @answer @mark @box @field @file @link]")
        d.page(text("other page"), "/Annots [@far]")
        js = "<< /S /JavaScript /JS (app.alert\\(1\\)) >>"
        who = "/M (D:20260102030405Z) /F 4"
        d.put("note", "<< /Type /Annot /Subtype /Text /NM (n1) /T (Kim Haneul) /Contents (first remark) /RC (<body><p>formatted remark</p></body>) /Popup @pop /Rect [40 40 60 60] /P @p1 %s >>" % who)
        d.put("pop", "<< /Type /Annot /Subtype /Popup /Parent @note /Rect [60 60 200 200] /Open true >>")
        d.put("answer", "<< /Type /Annot /Subtype /Text /NM (n2) /T (Lee Bada) /Contents (the answer) /IRT @note /RT /R /Rect [40 40 60 60] %s >>" % who)
        d.put("mark", "<< /Type /Annot /Subtype /Highlight /NM (n3) /T (Kim Haneul) /Contents (marked) /QuadPoints [40 250 100 250 40 236 100 236] /Rect [40 236 100 250] /C [1 1 0] /A %s /AA << /E %s >> %s >>" % (js, js, who))
        d.put("box", "<< /Type /Annot /Subtype /Square /NM (n4) /T (Lee Bada) /Contents (boxed) /Rect [200 40 260 80] /C [1 0 0] /StructParent 0 /Own @p2 /AP << /N @ap >> %s >>" % who)
        d.put("field", "<< /Type /Annot /Subtype /Widget /FT /Tx /T (f) /Rect [0 0 200 100] /AP << /N @ap >> /F 4 >>")
        d.put("ap", "/Type /XObject /Subtype /Form /BBox [0 0 200 100]", "0 0 200 100 re f")
        d.put("file", "<< /Type /Annot /Subtype /FileAttachment /Rect [340 40 360 60] /FS << /Type /Filespec /F (a.txt) /EF << /F @data >> >> /Contents (attached) /F 4 >>")
        d.put("data", "/Type /EmbeddedFile", "ATTACHEDDATA")
        d.put("link", "<< /Type /Annot /Subtype /Link /Rect [40 100 90 120] /A << /S /URI /URI (https://example.com/link) >> >>")
        d.put("far", "<< /Type /Annot /Subtype /Text /Contents (far away) /IRT @note /Rect [40 40 60 60] >>")
        d.save(work / "said.pdf")
        want = [("Text", "Kim Haneul", "first remark"), ("Text", "Lee Bada", "the answer"), ("Highlight", "Kim Haneul", "marked"), ("Square", "Lee Bada", "boxed")]
        far = [("Text", "", "far away")]

        def listed(name):
            return [(x["page"], (x["type"], x["author"], x["contents"])) for x in cli("annots", name)[1].get("annots", [])]
        run(bad, "merge", "-o", "both.pdf", "to.pdf", "said.pdf")
        run(bad, "merge", "-o", "twice.pdf", "to.pdf", "said.pdf:1", "said.pdf:1")
        run(bad, "pages", "to.pdf", "--insert", "said.pdf:2@1", "-o", "other.pdf")
        for name, comm in (("both.pdf", [(4, w) for w in want] + [(5, w) for w in far]), ("twice.pdf", [(4, w) for w in want] + [(5, w) for w in want]), ("other.pdf", [(1, w) for w in far])):
            got = listed(name)
            if got != comm:
                bad.append("%s has the comments %s" % (name, got))
        look(bad, "both.pdf", gone=("app.alert", "/StructParent ", "/Own", "ATTACHEDDATA"), there=["formatted remark", "/IRT", "/Popup", "/Open true", "example.com/link"])
        look(bad, "other.pdf", gone=("/IRT", "commented", "first remark"), there=["far away"])
        shown(bad, "field", "both.pdf", 4, (True, False))
        run(bad, "annots", "twice.pdf", "set", "--name", "n4", "--key", "color", "--value", "0,0,1", "-o", "blue.pdf")        # one of the two copies: the other one keeps its look
        c = everything(work / "blue.pdf") if (work / "blue.pdf").exists() else ""
        if "0 0 200 100 re f" not in c:
            bad.append("both copies of a comment changed")
        return "comments", bad

    def part_of_file():
        """One page of another file: the pictures of its other pages, and a page that a resource leads to, stay where they are."""
        bad = []
        three().save(work / "goal.pdf")
        d = dict((w[0], w[1]) for w in ways())["shared_pictures"]
        d.tree = d.tree.replace("/XObject", "/Properties << /MC0 << /Own @p2 /Kept (KEPTWORD) >> >> /XObject")
        d.o["c1"] = ("", b"/Span /MC0 BDC " + d.o["c1"][1] + b" EMC")
        d.save(work / "stock.pdf")
        run(bad, "merge", "-o", "part.pdf", "goal.pdf", "stock.pdf:1,3")
        look(bad, "part.pdf", gone=("SECRETPICTURE",), there=["PICTUREOFONE", "KEPTWORD"])
        if (work / "part.pdf").exists() and everything(work / "part.pdf").count("SECRETPAGE") != 1:                      # the one of goal.pdf
            bad.append("the page that was not asked for is in the file")
        return "part_of_file", bad

    def new_words():
        """A comment with a new text and a new name: the old ones are nowhere in the file, neither as formatted text nor in the window of the comment."""
        bad, d = [], Pdf()
        d.page(text("page"), "/Annots [@note @pop]")
        d.put("note", "<< /Type /Annot /Subtype /Text /NM (n1) /T (SECRETNAME) /Contents (SECRETWORDS) /RC (<body><p>SECRETRICH</p></body>) /Popup @pop /Rect [40 40 60 60] /F 4 >>")
        d.put("pop", "<< /Type /Annot /Subtype /Popup /Parent @note /Rect [60 60 200 200] /T (SECRETNAME) /Contents (SECRETWINDOW) >>")
        d.save(work / "old.pdf")
        run(bad, "annots", "old.pdf", "set", "--name", "n1", "--key", "contents", "--value", "new words", "-o", "new1.pdf")
        run(bad, "annots", "new1.pdf", "set", "--name", "n1", "--key", "author", "--value", "Park Sol", "-o", "new2.pdf")
        look(bad, "new2.pdf", there=["new words", "Park Sol"])
        return "new_words", bad

    def format_words():
        """A word that every PDF has in it can be removed from the text; the same word as a name that the document gave to something is found."""
        bad, d = [], Pdf()
        words = ["Contents", "Page", "Resources", "Helvetica", "Font", "stream", "Written", "age"]
        d.page("BT /F1 12 Tf " + " ".join("1 0 0 1 40 %d Tm (say %s here) Tj" % (270 - 20 * i, w) for i, w in enumerate(words)) + " ET")
        d.save(work / "words.pdf")
        for w in words:
            run(bad, "redact", "words.pdf", "--text", w, "-o", "w_%s.pdf" % w)
        for name, cat, trailer in (("info", "", "/Info @own"), ("layer", "/OCProperties << /OCGs [@own] /D << >> >>", ""), ("place", "/Dests << /Contents [@p1 /Fit] >>", "")):
            d.put("own", "<< /Contents (x) >>" if name == "info" else "<< /Type /OCG /Name (Contents) >>")
            d.cat, d.trailer = cat, trailer
            d.save(work / ("own_%s.pdf" % name))
            if cli("verify", "own_%s.pdf" % name, "--expect-gone", "Contents")[0] == 0:
                bad.append("%s: a name of the document was passed over" % name)
        return "format_words", bad

    def edit_tight():
        """A word is replaced in a line that touches its neighbours, level and turned: the neighbours stay."""
        bad = []
        for name, m in (("level", "1 0 0 1 60 200"), ("sloping", "0.866 0.5 -0.5 0.866 60 100"), ("upright", "0 1 -1 0 200 40")):
            d, rows = Pdf(), ["Send it by Friday noon", "to the Seoul office in", "the main building now"]
            d.page("BT /F1 10 Tf %s Tm %s ET" % (m, " 0 -9 Td ".join("(%s) Tj" % x for x in rows)))
            d.save(work / ("tight_%s.pdf" % name))
            run(bad, "replace-text", "tight_%s.pdf" % name, "--find", "Seoul", "--with", "Busan", "-o", "edited_%s.pdf" % name)
            got = " ".join(p.get("text", "") for p in cli("text", "edited_%s.pdf" % name)[1].get("pages", []))
            if sorted(got.split()) != sorted(" ".join(rows).replace("Seoul", "Busan").split()):
                bad.append("%s: the page says %r" % (name, got))
        return "edit_tight", bad

    def bookmarks():
        """30,000 bookmarks side by side: the program saves the file, and does not end in the middle of it."""
        bad, d, n = [], three(), 30000
        for i in range(n):
            d.put("b%d" % i, "<< /Title (b%d) /Parent @marks %s %s /Dest [@p%d /Fit] >>" % (i, "/Prev @b%d" % (i - 1) if i else "", "/Next @b%d" % (i + 1) if i < n - 1 else "", 1 + i % 3))
        d.put("marks", "<< /Type /Outlines /First @b0 /Last @b%d /Count %d >>" % (n - 1, n))
        d.cat = "/Outlines @marks"
        d.save(work / "marks.pdf")
        for args, left in ((("resave", "marks.pdf"), n), (("pages", "marks.pdf", "--delete", "2"), n * 2 // 3)):
            run(bad, *args, "-o", "marks.out.pdf", "--overwrite")
            got = everything(work / "marks.out.pdf").count("/Title(b") if (work / "marks.out.pdf").exists() else 0
            if got != left:
                bad.append("%s: %d bookmarks, not %d" % (args[0], got, left))
        return "bookmarks", bad

    def shared_content():
        """What a page which stays has in common with the removed one stays: content, also in a damaged file where the removed page is that content itself, and a form field that both show."""
        bad = []
        for name in ("shared", "double"):
            d = Pdf()
            d.page(text("SECRETPAGE"))
            d.page(text("second page"))
            d.put("both", "/Type /Page /Parent @tree /MediaBox [0 0 400 300] /Resources << >>", text("common line", 200))
            d.o["p1"] = (d.o["p1"][0].replace("@c1", "[@both @c1]"), None)
            d.o["p2"] = (d.o["p2"][0].replace("@c2", "[@both @c2]"), None)
            d.kids = ["@p1", "@p2"] if name == "shared" else ["@both", "@p2"]
            d.save(work / (name + ".pdf"))
            run(bad, "pages", name + ".pdf", "--delete", "1", "-o", name + ".out.pdf")
            look(bad, name + ".out.pdf", there=["common line", "second page"])
        d = three("/Annots [@w]", "/Annots [@w]")
        d.put("f", "<< /FT /Tx /T (both) /V (KEPTVALUE) /Kids [@w] >>")
        d.put("w", "<< /Type /Annot /Subtype /Widget /Rect [40 40 200 60] /Parent @f /F 4 >>")
        d.cat = "/AcroForm << /Fields [@f] >>"
        d.save(work / "widget.pdf")
        run(bad, "pages", "widget.pdf", "--delete", "2", "-o", "widget.out.pdf")
        look(bad, "widget.out.pdf", gone=("SECRET", "/Kids[]"), there=["KEPTVALUE", "/AcroForm"])
        return "shared_content", bad

    def field_circle():
        """Damaged files. The kids of a field lead back to it, twice in every round: the program answers, and the field stays. A form of 20,000 levels is refused with a message."""
        bad, d = [], three("/Annots [@w]")
        d.put("w", "<< /Type /Annot /Subtype /Widget /Rect [40 40 200 60] /Parent @f1 /F 4 >>")
        d.put("f1", "<< /FT /Tx /T (circle) /V (KEPTVALUE) /Kids [@f2 @f1 @w @f2 @f1 @f2] >>")
        d.put("f2", "<< /T (round) /Parent @f1 /Kids [@f1 @f2 @f2 @f1 @f2 @f1] >>")
        d.cat = "/AcroForm << /Fields [@f1] >>"
        d.save(work / "circle.pdf")
        run(bad, "pages", "circle.pdf", "--delete", "2", "-o", "circle.out.pdf")
        look(bad, "circle.out.pdf", there=["KEPTVALUE", "first page", "third page"])
        d, n = three("/Annots [@f20000]"), 20000
        for i in range(n + 1):
            d.put("f%d" % i, "<< /T (f) %s %s >>" % ("/Parent @f%d" % (i - 1) if i else "", "/Kids [@f%d]" % (i + 1) if i < n else "/Type /Annot /Subtype /Widget /FT /Tx /Rect [0 0 9 9] /P @p1"))
        d.cat = "/AcroForm << /Fields [@f0] >>"
        d.save(work / "deep.pdf")
        rc, doc = cli("pages", "deep.pdf", "--delete", "2", "-o", "deep.out.pdf")
        if not doc or rc and "nested too deeply" not in json.dumps(doc.get("error")):
            bad.append("20,000 levels: exit status %d %s" % (rc, doc.get("error", "no answer")))
        return "field_circle", bad

    def split():
        """The parts of a file are the same as the same pages taken out one part at a time, whether there are many parts or few."""
        bad = []
        long_file("whole.pdf", 200)
        starts = [1, 2, 3, 4, 70, 71, 72, 73, 150, 199, 200, 201]
        plain = lambda p: re.sub(rb"/ID ?\[.*?\]|D:20\d{12}|startxref\s+\d+", b"", (work / p).read_bytes(), flags=re.S)
        doc = run(bad, "split", "whole.pdf", "--at", ",".join(map(str, starts[1:-1])), "--pattern", "whole.%d.pdf")
        got = [(x.get("first"), x.get("last"), x.get("pages")) for x in doc.get("files", [])]
        if got != [(x, y - 1, y - x) for x, y in zip(starts, starts[1:])]:
            bad.append("the parts are %s" % got)
        for i, (x, y) in enumerate(zip(starts, starts[1:]), 1):
            if i in (1, 4, 5, 9, 11):
                run(bad, "pages", "whole.pdf", "--order", "%d-%d" % (x, y - 1), "-o", "part.%d.pdf" % i)
                if not bad and plain("part.%d.pdf" % i) != plain("whole.%d.pdf" % i):
                    bad.append("part %d is not what its pages are" % i)
        return "split", bad

    def long_file(name, n, fields=False, equal=0, own=0):
        """n pages, each with a comment or a field, and with own objects that nobody knows; equal: further objects that are different, but not in their length"""
        d = Pdf()
        for i in range(1, n + 1):
            for k in range(own):
                d.put("o%d_%d" % (i, k), "[%d %d]" % (i, k))
            d.page(text("page %d" % i), "/Annots [@a%d]" % i + (" /MkOwn [%s]" % " ".join("@o%d_%d" % (i, k) for k in range(own)) if own else ""))
            d.put("a%d" % i, "<< /Type /Annot /Subtype /Widget /FT /Tx /T (f%d) /V (v) /Rect [40 40 90 60] /P @p%d >>" % (i, i) if fields else
                  "<< /Type /Annot /Subtype /Square /Contents (c%d) /Rect [40 40 90 60] /P @p%d >>" % (i, i))
        for i in range(equal):
            d.put("e%d" % i, "<< /Type /MkOwn /Number %07d >>" % i)
        d.cat = ("/AcroForm << /Fields [%s] >>" % " ".join("@a%d" % i for i in range(1, n + 1)) if fields else "") + ("/MkOwn [%s]" % " ".join("@e%d" % i for i in range(equal)) if equal else "")
        d.save(work / name)

    def speed():
        """Four times as many pages may take a little more than four times as long, not sixteen times. One after the other, since they are timed."""
        bad = []
        for k in (1, 4):
            long_file("m_%d.pdf" % k, 1500 * k)
            long_file("f_%d.pdf" % k, 1500 * k, True)
            long_file("e_%d.pdf" % k, 1, False, 30000 * k)
            long_file("s_%d.pdf" % k, 50 * k, own=500)
            long_file("t_%d.pdf" % k, 400 * k)

        def took(k, args):
            t0 = time.perf_counter()
            run(bad, *[x.replace("%d", str(k)) for x in args])
            return time.perf_counter() - t0
        base = took(1, ("version",))                                             # what it costs to start the program, at best
        for what, args in (("rotate", ("pages", "m_%d.pdf", "--rotate", "1:90")), ("fields", ("pages", "f_%d.pdf", "--delete", "2")), ("merge", ("pages", "m_%d.pdf", "--insert", "m_%d.pdf@1")),
                           ("page numbers", ("stamp", "m_%d.pdf", "--pageno", "{page}")), ("flatten", ("flatten", "f_%d.pdf")), ("save", ("resave", "e_%d.pdf")),
                           ("redact", ("redact", "m_%d.pdf", "--text", "page")), ("edit", ("replace-text", "t_%d.pdf", "--find", "page", "--with", "side", "--all")),
                           ("split", ("split", "s_%d.pdf", "--every", "1", "--pattern", "timed.%03d.pdf"))):
            args = (*args, *(() if what == "split" else ("-o", "timed.pdf")), "--overwrite")
            for again in range(3):                                               # a machine that is busy with something else for a moment is no fault
                base = min(base, took(1, ("version",)))
                t = [max(took(k, args) - base, 0.2) for k in (1, 4)]
                print("  %-14s %6.2f s %6.2f s" % (what, *t), flush=True)
                if t[1] <= 8 * t[0]:
                    break
            else:
                bad.append("%s: %.1f s, and %.1f s for four times as much" % (what, *t))
        return "speed", bad

    jobs = {"layers": layers, "flatten": flatten, "comments": comments, "part_of_file": part_of_file, "new_words": new_words, "format_words": format_words, "edit_tight": edit_tight, "bookmarks": bookmarks,
            "shared_content": shared_content, "field_circle": field_circle, "split": split}
    for w in ways():
        jobs[w[0]] = lambda w=w: removed(*w)
    failed = 0
    try:
        only = [x for x in a.only.split(",") if x]
        with ThreadPoolExecutor(max_workers=2) as ex:
            done = list(ex.map(lambda k: jobs[k](), [k for k in jobs if not only or k in only]))
        if not only or "speed" in only:
            done.append(speed())
        for name, bad in done:
            failed += bool(bad)
            print("%-16s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
