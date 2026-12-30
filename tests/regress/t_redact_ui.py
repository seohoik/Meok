#!/usr/bin/env python3
"""t_redact_ui.py: the review panel, the selection and the "verified" line of the window (1.0.1).

    python3 tests/regress/t_redact_ui.py --exe build/out/release/Meok.exe [--runner CMD] [--jobs N] [--only NAME,...] [--work DIR] [--keep]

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
    write_objects(path, objs)


def make_pages(path: Path, pages, box=(612, 792)):
    """Several pages, each as the lines of make_pdf."""
    objs = ["<< /Type /Catalog /Pages 2 0 R >>", "", "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    kids = []
    for lines in pages:
        body = "BT " + " ".join("/F1 %g Tf 1 0 0 1 %g %g Tm (%s) Tj" % (s, x, y, t) for x, y, s, t in lines) + " ET"
        kids.append("%d 0 R" % (len(objs) + 1))
        objs.append("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 %d %d] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % (*box, len(objs) + 2))
        objs.append("<< /Length %d >>\nstream\n%s\nendstream" % (len(body), body))
    objs[1] = "<< /Type /Pages /Count %d /Kids [%s] >>" % (len(kids), " ".join(kids))
    write_objects(path, objs)


def write_objects(path: Path, objs):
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
def dump(d, name):
    return json.loads((d / "out" / (name + ".json")).read_text("utf-8"))


def tool_takes_the_click(d, state):
    """A click that opens the edit box or places a note leaves the tick of the item under it alone, and the tool gets it."""
    bad = []
    for name, at in (("edit", lambda j: j["annot"]["textedit"]["box_open"]), ("note", lambda j: j["annot"]["editor"]["open"])):
        j = dump(d, name)
        if j["redact"]["panel"]["selected"] != 2:
            bad.append("%s: %d of 2 items are still ticked" % (name, j["redact"]["panel"]["selected"]))
        if not at(j):
            bad.append("%s: the click did not reach the tool" % name)
    return bad


def new_text_copied(d, state):
    s = state["selection"]
    return [] if "Busan" in s["text"] and "Busan" in s["clipboard"] else ["the page says Busan, the selection %r and the clipboard %r" % (s["text"], s["clipboard"])]


def undone_then_saved(d, state):
    """Apply, Ctrl+Z, another change, Ctrl+S: the document goes to its own file, which still says everything."""
    c = content(d / "in.pdf")
    bad = [] if A.encode() in c and B.encode() in c else ["the undone redaction is in the file"]
    if b"/Highlight" not in c or state["annot"]["dirty"]:
        bad.append("the highlight was not saved: %r" % state["redact"]["dialog"].get("banner_text"))
    return bad


def last_undone_then_saved(d, state):
    """Two redactions, the second undone: the first is saved under the new name and proved, the second number stays."""
    out = d / "in_가림.pdf"
    if not out.exists():
        return ["not saved: %r" % state["redact"]["dialog"].get("banner_text")]
    c = content(out)
    return (["the first redaction is not in the file"] if b"1234568" in c else []) + ([] if B.encode() in c else ["the undone redaction is in the file"]) + passed(d, state)


def passed(d, state):
    v = state["redact"]["dialog"]
    return [] if v["banner"] == "pass" and v["passed"] else ["the result is %r: %r" % (v["banner"], v.get("banner_text"))]


def words(state):
    """The text of the document that the window shows at the end (READ_ALL), without its line breaks."""
    return " ".join(state["selection"]["text"].split())


def reads(*want, gone=(), marks=None):
    """After the save the window is on the new file: what it says, and what it must not say any more. marks: how many marks were ticked when the confirmation was open."""
    def check(d, state):
        t = words(state)
        bad = ["%r is not in %r" % (w, t) for w in want if w not in t] + ["%r is still in %r" % (w, t) for w in gone if w in t] + passed(d, state)
        n = dump(d, "asked")["redact"]["panel"]["selected"]
        return bad + (["%d marks were applied, not %d" % (n, marks)] if marks is not None and n != marks else [])
    return check


def mark_lost(d, state):
    """The words under a mark were written over: the mark is unticked, and the panel says so. Ctrl+Z brings the words back, and the mark with its tick."""
    p, q = dump(d, "gone")["redact"], dump(d, "back")["redact"]
    bad = [] if p["panel"]["selected"] == 0 and p["panel"]["warnings"] and p["marks"][0]["lost"] else ["the mark still stands where its words were: %r, warnings %r" % (p["marks"], p["panel"]["warnings"])]
    return bad + ([] if q["panel"]["selected"] == 1 and not q["panel"]["warnings"] and not q["marks"][0]["lost"] else ["Ctrl+Z did not bring the mark back: %r" % q["marks"]])


def list_follows(d, state):
    """One of two was unticked. The other one is written over, then Ctrl+Z, then a stamp with a third number: the list is that of the page each time, and the tick that was taken away stays away."""
    bad = []
    for name, want in (("less", {B: True}), ("again", {A: False, B: True}), ("more", {A: False, B: True, "010-1234-5678": True})):
        have = {r["text"]: r["checked"] for r in dump(d, name)["redact"]["panel"]["rows"] if r.get("kind") == "hit"}
        if have != want:
            bad.append("%s: the list is %r, not %r" % (name, have, want))
    return bad


def list_stays(d, state):
    """What was reviewed is still there after the cleaning: one of two unticked, and a mark."""
    p = state["redact"]["panel"]
    return [] if (p["hits"], p["selected"], len(state["redact"]["marks"])) == (2, 2, 1) else ["%d found, %d ticked, %d marks" % (p["hits"], p["selected"], len(state["redact"]["marks"]))]


def pages_went_along(d, state):
    """Page 1 taken out, page 2 turned, a page put in: the ticks and the mark (the name on the second page) are on the pages that they were made on. Two of the four numbers were unticked."""
    c = content(d / "out.pdf")
    bad = ["%r is not in the file" % w for w in (b"P2 " + B.encode(), b"P3 900101-", b"P4 " + B.encode()) if w not in c] + ["%r is still in the file" % w for w in (b"Alice", b"234568", b"P1") if w in c]
    n = dump(d, "asked")["redact"]["panel"]["selected"]
    return bad + passed(d, state) + ([] if n == 2 else ["%d marks were applied, not 2" % n])


def second_repaired(d, state):
    """Two redactions wait. The number of the second one is still there (a test puts it on the page), the save fails, and "mark all remaining" marks that number: the page stays text."""
    out = d / "in_가림.pdf"
    if not out.exists():
        return ["not saved: %r" % state["redact"]["dialog"].get("banner_text")]
    c = content(out)
    failed = dump(d, "failed")["redact"]["dialog"]
    bad = [] if failed["banner"] == "fail" else ["the first save did not fail: %r" % failed["banner"]]
    return bad + (["the page became a picture"] if b"Signed by" not in c else []) + (["the number is still in the file"] if b"345674" in c else []) + passed(d, state)


def left_is_told(d, state):
    """The office number stands on 459 lines, one of them is redacted, and it is put on the page again before the save. The 458 that were left on purpose filled the list of the check, and the one
    that was not was neither listed nor counted: the file was saved with it, as verified."""
    v = state["redact"]["dialog"]
    files = sorted(p.name for p in d.glob("in_*.pdf"))
    return ([] if v["banner"] == "fail" and v["kept"] == 458 else ["the result is %r with %d kept: %r" % (v["banner"], v["kept"], v.get("banner_text"))]) + (["saved: %r" % files] if files else [])


def many_findings(path):
    """A report of the check with more notes than the window had lines for, and the failures after them, on more pages than it had places for."""
    make_pdf(path, TWO)
    note = "'025...' on page %d looks like a phone number that the search did not find. Look at it, and mark it if it has to go."
    fail = "'900...' remains in page %d text -> mark area (Shift+X / --rect) or rasterise (--rasterise)"
    finds = [{"check": "V11", "severity": "warning", "page": n, "where": "page", "message": note % n, "message_ko": note % n} for n in range(1, 121)]
    finds += [{"check": "V2", "severity": "fail", "page": n, "where": "page", "message": fail % n, "message_ko": fail % n} for n in range(1, 91)]
    report = {"verify": {"result": "fail", "passed": False, "remaining": 90, "warnings": 120, "kept_by_choice": 0, "checks": [{"id": "V2", "name": "targets_gone_pages", "status": "fail"}], "findings": finds}}
    (path.parent / "report.json").write_text(json.dumps(report), encoding="utf-8")


def failures_first(d, state):
    v = state["redact"]["dialog"]
    lines, text = v["lines"], v.get("text", "")
    bad = [] if v["fix_pages"] == 90 else ["the repair knows %d pages, not 90" % v["fix_pages"]]
    bad += [] if len(lines) == 211 and all("remains" in s for s in lines[:90]) else ["%d lines, the first is %r" % (len(lines), lines[0])]
    flat = " ".join(text.split())
    return bad + ([] if "on page 120 looks" in flat and flat.index("page 90 text") < flat.index("looks like") else ["the box holds %d characters: %r" % (len(text), flat[-80:])])


def every_name(d, state):
    """The ninth name was dropped without a word, and the names after the fourth stood outside the panel."""
    p = state["redact"]["panel"]
    found = {r["text"] for r in p["rows"] if r.get("kind") == "hit"}
    missing = [n for n in PEOPLE if n not in found]
    return (["not searched: %r" % missing] if missing or p["name_count"] != len(PEOPLE) else []) + ([] if p.get("names_outside") == 0 and p.get("names_seen", 0) >= 4 else ["%r of the names are outside the panel" % p.get("names_outside")])


def allowed(d, state):
    """Forty-five entries on the allow list; the last one is on the page."""
    p = state["redact"]["panel"]
    texts = {r["text"] for r in p["rows"] if r.get("kind") == "hit" and r["checked"]}
    return [] if texts == {A} else ["ticked: %r" % sorted(texts)]


def with_allow_list(lines, entries):
    """The page, and settings that already hold these entries (a script line is too short for them)."""
    def write(path):
        make_pdf(path, lines)
        (path.parent / "prof").mkdir()
        (path.parent / "prof" / "settings.ini").write_text("AllowList = %s\n" % ";".join(entries), encoding="utf-8")
    return write


def no_room(d, state):
    """An item goes on the allow list of the settings, which is full: "Added" was said, and it was not there."""
    p = state["redact"]["panel"]
    return [] if p["selected"] == 1 else ["%d ticked, not 1" % p["selected"]]


def many_marks(d, state):
    n = len(state["redact"]["marks"])
    return [] if n == 405 else ["%d marks of 405" % n]


def box_in_sight(d, state):
    """The box over a line that runs out of the window, and the one of a note at the edge: they were hidden, and the keys still went into them."""
    bad = []
    for name in ("cut", "typed"):
        b = dump(d, name)["annot"]["textedit"]["box"]
        if not b or not b["visible"] or not b["indicator_visible"]:
            bad.append("%s: the box is not in sight: %r" % (name, b))
    b = dump(d, "typed")["annot"]["textedit"]["box"]
    if not b.get("text", "").startswith("The Second line"):
        bad.append("the click took another word: %r" % b.get("text"))
    e = dump(d, "note")["annot"]["editor"]
    return bad + ([] if e["open"] and e["visible"] and e["text"] == "At the edge" else ["the note's box: %r" % e])


def went_along(*names, kept):
    """What was left on purpose is still in the saved file, what was redacted is not, and the check says so: the pages or the line changed between the redaction and its save."""
    def check(d, state):
        v = state["redact"]["dialog"]
        out = [p for p in d.glob("in_*.pdf")] + ([d / "part.pdf"] if (d / "part.pdf").exists() else [])
        if len(out) != len(names):
            return ["written: %r, not %d files: %r %r" % ([p.name for p in out], len(names), v.get("banner_text"), [s for s in v["lines"] if "\u2716" in s])]
        bad = []
        for p, (want, gone) in zip(out, names):
            c = content(p)
            bad += ["%s: %r is not in it" % (p.name, w) for w in want if w.encode() not in c] + ["%s: %r is still in it" % (p.name, w) for w in gone if w.encode() in c]
        return bad + passed(d, state) + ([] if v["kept"] == kept else ["%d kept, not %d" % (v["kept"], kept)])
    return check


def kept_text(d, state):
    """One of two equal numbers was left, and its line edited before the save: it is found where it is now, not named as one that was missed."""
    t = words(state)
    return went_along(([], []), kept=1)(d, state) + ([] if "The late resident %s end" % A in t and "Copy 900101-" in t and t.count("234568") == 1 else ["the page says %r" % t])


def right_page_repaired(d, state):
    """The organiser's save finds a number on the third page of the document, which is the second one of the file it writes: the repair marks it there, and no other page."""
    f = dump(d, "failed")["redact"]["dialog"]
    bad = [] if f["banner"] == "fail" and f["fix_button"] and f["fix_pages"] == 1 else ["the first save: %r, %d pages to repair" % (f["banner"], f["fix_pages"])]
    out = d / "in_가림.pdf"
    if not out.exists():
        return bad + ["not saved: %r" % state["redact"]["dialog"].get("banner_text")]
    c = content(out)
    return bad + ["%r is not in the file" % w for w in ("P1 ", "P2 ", "P3 ", "P4 ") if w.encode() not in c] + (["the number is still in the file"] if b"234568" in c or b"345674" in c else []) + passed(d, state)


def shown_is_extracted(d, state):
    """Six pages, the second one turned, the third one to be removed, a blank one, and three of another file: what is selected is written as it is shown."""
    c = content(d / "part.pdf")
    bad = ["%s is not in the file" % w for w in ("P1", "P2", "P4", "B1", "B2", "B3") if b"(%s)" % w.encode() not in c] + (["P3, which was taken out, is in the file"] if b"(P3)" in c else [])
    n, turned = c.count(b"/Type/Page/") + c.count(b"/Type/Page>") + c.count(b"/Type /Page ") + c.count(b"/Type/Page\n"), b"/Rotate 90" in c
    return bad + ([] if turned else ["the page is not turned"]) + ([] if "9" in state["organiser"]["message"] else ["the organiser says %r" % state["organiser"]["message"]]) + ([] if n in (0, 9) else ["%d pages" % n])


def two_files(path):
    make_pages(path, [[(200, 400, 60, "P%d" % n)] for n in range(1, 7)])
    make_pages(path.parent / "b.pdf", [[(200, 400, 60, "B%d" % n)] for n in range(1, 4)])


def extract_is_checked(d, state):
    """A redaction that is not saved yet: two of its pages are written to a file of their own and proved; with a number put back on purpose nothing is written, and the result says where."""
    ok = d / "part.pdf"
    c = content(ok) if ok.exists() else b""
    f = state["redact"]["dialog"]
    return ([] if b"P2 " in c and b"P4 " in c and b"P1 " not in c else ["the pages were not written"]) + (["the number is in the extract"] if b"234568" in c else []) + \
           (["an extract with a number that was missed was written"] if (d / "bad.pdf").exists() else []) + ([] if f["banner"] == "fail" else ["the result says %r" % f["banner"]])


def keyboard_stays(d, state):
    """A search that is started from the page puts the keyboard on the list; the one that follows a name leaves it in the box, where the next name is typed."""
    a, p = dump(d, "first")["redact"]["panel"], state["redact"]["panel"]
    return ([] if a["has_focus"] else ["the list has no keyboard after the search"]) + ([] if p["focus_edit"] == "name" else ["the box lost the keyboard"]) + ([] if len(p["names"]) == 2 else ["names: %r" % p["names"]])


def progress_moves(d, state):
    r = dump(d, "mid")["redact"]
    return [] if r["progress_ticks"] > 0 or not r["panel"]["scanning"] else ["the line about the progress stands still"]


def pressed_twice(d, state):
    """The page organiser holds a change that is not saved: the first try to open a file is refused with a word, the second one opens it, as the word says."""
    m = dump(d, "mid")
    return ([] if m["frame"]["path"].endswith("in.pdf") and m["organiser"]["open"] and m["organiser"]["message"] else ["the first press: %r %r" % (m["frame"]["path"], m["organiser"].get("message"))]) + \
           ([] if state["frame"]["path"].endswith("b.pdf") and not state["organiser"]["open"] else ["the second press: %r" % state["frame"]["path"]])


def all_thumbnails(d, state):
    t = state["organiser"]["thumbnails"]
    return [] if t["visible"] > 100 and t["visible_missing"] == 0 else ["%d of %d pages in view have no picture" % (t["visible_missing"], t["visible"])]


def fine_wheel(d, state):
    a, b = dump(d, "a")["organiser"], dump(d, "b")["organiser"]
    return ([] if a["view"]["scroll"] > 0 else ["four quarters of a notch did not scroll"]) + ([] if b["size"] == 1 else ["three quarters of a notch with Ctrl changed the size to %d" % b["size"]]) + \
           ([] if state["organiser"]["size"] == 2 else ["a whole notch with Ctrl up gave size %d" % state["organiser"]["size"]])


def left_then_taken(d, state):
    """The number in a bookmark was unticked for the first redaction and ticked for the second one, both before the save: it is gone, and nothing counts as left on purpose."""
    out = d / "in_가림.pdf"
    if not out.exists():
        return ["not saved: %r" % state["redact"]["dialog"].get("banner_text")]
    return (["the number of the bookmark is in the file"] if b"345674" in content(out) else []) + (["something counts as left on purpose"] if state["redact"]["dialog"]["kept"] else []) + passed(d, state)


def number_in_bookmark(path):
    """One number on the page, another one in the title of a bookmark."""
    make_pdf(path, [TWO[0], TWO[2]], extra=["<< /Type /Outlines /Count 1 /First 7 0 R /Last 7 0 R >>", "<< /Title (Resident %s) /Parent 6 0 R /Dest [3 0 R /Fit] >>" % B], root="/Outlines 6 0 R")


def form_goes(d, state):
    return reads("Name:", gone=("1234568",))(d, state) + (["the number is in the file"] if b"1234568" in content(d / "out.pdf") else [])


def form(path):
    """A form with a number in a field, drawn by the field's own picture."""
    look = "/Tx BMC q BT /F1 12 Tf 2 5 Td (%s) Tj ET Q EMC" % A
    page = "BT /F1 12 Tf 40 700 Td (Name: Alice Example) Tj ET"
    write_objects(path, ["<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [6 0 R] /DA (/F1 12 Tf 0 g) /DR << /Font << /F1 5 0 R >> >> >> >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
                         "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R /Annots [6 0 R] >>",
                         "<< /Length %d >>\nstream\n%s\nendstream" % (len(page), page), "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
                         "<< /Type /Annot /Subtype /Widget /FT /Tx /T (number) /V (%s) /DA (/F1 12 Tf 0 g) /F 4 /Rect [40 640 240 660] /P 3 0 R /AP << /N 7 0 R >> >>" % A,
                         "<< /Type /XObject /Subtype /Form /BBox [0 0 200 20] /Resources << /Font << /F1 5 0 R >> >> /Length %d >>\nstream\n%s\nendstream" % (len(look), look)])


TWO = [(40, 700, 12, "Resident %s end" % A), (40, 660, 12, "Resident %s end" % B), (40, 620, 12, "Signed by Alice Example today")]
TABLE = [(30 + 70 * (i % COLS), 760 - 18 * (i // COLS), 8, "C%03d" % i) for i in range(ROWS * COLS)]
ODD_MARK = [(40, 700, 12, "Resident %s end" % A), (40, 660, 12, "Other 900101 # 1234567 end")]                # a number sign is no mark of the search
# what an edit of the line at y = 700 looks like: into the mode, a click on the line, the new text, Enter, out of the mode
EDIT = "cmd CmdEditText\nclick-pt 1 60 88\nsleep 200\nwait-idle 5000\nclear\ntype \"%s\"\nsleep 200\nkey Enter\nsleep 300\nwait-idle 5000\nkey Esc\nsleep 100\nwait-idle 5000\n"
# a redaction that is applied and not saved yet; the save after it
HOLD = "red-hold-save 1\ncmd CmdRedactApply\nsleep 300\nred-confirm ok\nsleep 500\nwait-idle 10000\nsleep 300\nred-hold-save 0\n"
UNDO, REDO = ("cmd %s\nsleep 300\nwait-idle 5000\n" % c for c in ("CmdUndo", "CmdRedo"))
SAVE = "cmd CmdSave\nsleep 1200\nwait-idle 10000\nsleep 500\n"
# 1.1: the page changes after the search or under a mark. SELECT_NAME marks "Alice Example" of the line at 700, AREA_NAME draws a mark over it; APPLY_READ applies and reads what is left
AGENT = [(40, 700, 12, "Agent Alice Example left"), (40, 660, 12, "Other line here")]
FIT = "zoom fit-page\nwait-idle 5000\n"
SELECT_NAME = "drag-pt 1 73 88 150 88\nwait-idle 3000\ncmd CmdMarkSelection\nsleep 100\nwait-idle 3000\n"
AREA_NAME = "cmd CmdMarkArea\ndrag-pt 1 74 80 146 95\nkey Esc\nsleep 100\nwait-idle 3000\n"
APPLY_READ = APPLY.replace("red-confirm-set", "dump-state asked\nred-confirm-set") + "cmd CmdSelectAll\nsleep 200\nwait-idle 5000\ncmd CmdCopy\nsleep 100\n"
PAGES = [[(40, 700, 12, "P1 %s end" % A)], [(40, 700, 12, "P2 %s end" % B), (40, 400, 12, "Alice Example")], [(40, 700, 12, "P3 %s end" % A)], [(40, 700, 12, "P4 %s end" % B)]]
OFFICE = [[(40, 780 - 14 * n, 10, "Office 02-555-0199 line %d of %d" % (n, p)) for n in range(51)] for p in range(9)]
PEOPLE = ["Alice Example", "Bob Sample", "Carol Specimen", "Dave Template", "Erin Muster", "Frank Beispiel", "Grace Exemplar", "Heidi Modello", "Ivan Voorbeeld", "Judy Exempel"]
NAMES = [(40, 700 - 20 * n, 12, "Signed by %s today" % p) for n, p in enumerate(PEOPLE)]
ADD_NAMES = "".join("pii-focus name\ntype \"%s\"\npii-button plus\nsleep 100\nwait-idle 10000\n" % p for p in PEOPLE)
WIDE = [[(60, 700, 11, "The first line of an ordinary letter that runs over the page to its margin, as they do")], [(60, 700, 11, "Page two")], [(60, 700, 11, "Page three")]]
# name: (page, script, check); page: the lines of one page, a list of such pages, or what writes the file
CASES = {
    "click_is_for_the_tool": (TWO, OPEN + "zoom fit-page\n" + SCAN + "pii-button close\nsleep 200\ncmd CmdEditText\nclick-pt 1 150 88\nsleep 300\nwait-idle 5000\ndump-state edit\nkey Esc\nsleep 100\nkey Esc\n"
                              "sleep 100\ncmd CmdNote\nclick-pt 1 150 128\nsleep 300\ndump-state note\n" + END, tool_takes_the_click),
    "copy_after_edit": ([(40, 700, 12, "Seoul Phone 010-1234-5678 end")], OPEN + "zoom 100\nwait-idle 5000\ndrag-pt 1 41 88 300 88\nwait-idle 5000\n" + EDIT % "Busan Phone 010-9999-0000 end" +
                        "drag-pt 1 41 88 300 88\nsleep 200\nwait-idle 5000\ncmd CmdCopy\nsleep 100\n" + END, new_text_copied),
    "edit_then_apply": (TWO, OPEN + FIT + SCAN + "pii-row 2\nsleep 100\n" + EDIT % ("The late resident %s end" % A) + APPLY_READ + END, reads("The late resident 900101-", B, gone=("234568",), marks=1)),
    "edit_moves_selection": (AGENT, OPEN + FIT + SELECT_NAME + EDIT % "The secret Agent Alice Example left" + APPLY_READ + END, reads("The secret Agent left", gone=("Alice", "Example"), marks=1)),
    "edit_moves_area": (AGENT, OPEN + FIT + AREA_NAME + EDIT % "The secret Agent Alice Example left" + APPLY_READ + END, reads("The secret Agent left", gone=("Alice", "Example"), marks=1)),
    "edit_loses_mark": (AGENT, OPEN + FIT + SELECT_NAME + EDIT % "Nobody was here" + "dump-state gone\n" + UNDO + "dump-state back\n" + END, mark_lost),
    "edit_during_apply": (TWO, OPEN + FIT + SCAN + EDIT.split("sleep 300")[0] % ("No. resident %s end" % A) + APPLY_READ.replace("sleep 300", "sleep 900\nwait-idle 5000", 1) + END, reads("No. resident 900101-", gone=("234568", "345674"), marks=2)),
    "list_follows_the_page": (TWO, OPEN + FIT + SCAN + "pii-row 1\nsleep 100\n" + EDIT % "Nothing" + "dump-state less\n" + UNDO + "dump-state again\nred-test-leak 1 \"Tel 010-1234-5678\"\nsleep 500\nwait-idle 5000\ndump-state more\n" + END, list_follows),
    "pages_moved": (PAGES, OPEN + SCAN + "pii-row 2\nsleep 100\npii-row 4\nsleep 100\ngoto 2\nwait-idle 3000\n" + FIT + "drag-pt 2 41 388 75 388\nwait-idle 3000\ncmd CmdMarkSelection\nsleep 100\nwait-idle 3000\n"
                    "org-open\nwait-idle 10000\norg-click 1\norg-cmd delete\norg-click 2\norg-cmd rotate-right\norg-cmd blank\norg-save\nsleep 1500\nwait-idle 20000\norg-close\nsleep 300\nwait-idle 5000\n" + APPLY_READ + END,
                    pages_went_along),
    "form_becomes_text": (form, OPEN + SCAN + "cmd CmdFlatten\nsleep 500\nwait-idle 5000\n" + APPLY_READ + END, form_goes),
    "clean_keeps_the_list": (TWO, OPEN + FIT + SCAN + "pii-row 1\nsleep 100\ndrag-pt 1 41 168 75 168\nwait-idle 3000\ncmd CmdMarkSelection\nsleep 100\nwait-idle 3000\nred-open-confirm san\nsleep 300\n"
                             "red-confirm-set target clean.pdf\nred-confirm ok\nsleep 1200\nwait-idle 10000\nsleep 500\n" + END, list_stays),
    "mask_after_search": (TWO, OPEN + SCAN + "pii-button rrn7\nsleep 300\nwait-idle 10000\n" + APPLY + END, digits_gone),
    "mask_during_search": (TWO, OPEN + "pii-delay 1200\ncmd CmdPiiScan\nsleep 200\npii-button rrn7\npii-delay 0\nsleep 1800\nwait-idle 10000\n" + APPLY + END, digits_gone),
    "mask_keeps_ticks": (TWO, OPEN + SCAN + "pii-row 1\nsleep 100\npii-button rrn7\nsleep 300\nwait-idle 10000\n" + APPLY + END, one_left),
    "mask_search_cancelled": (TWO, OPEN + SCAN + "pii-delay 3000\npii-button rrn7\nsleep 200\nkey Esc\nsleep 600\nwait-idle 10000\n" + END, back_to_list),
    "name_during_search": (TWO, OPEN + "pii-delay 1200\ncmd CmdPiiScan\nsleep 200\npii-focus name\ntype \"Alice Example\"\npii-button plus\npii-delay 0\nsleep 1800\nwait-idle 10000\n" + END, name_found),
    "form_not_read": (deep_form, OPEN + SCAN + END, said_incomplete),
    "possible_number": (ODD_MARK, OPEN + SCAN + APPLY.replace("vd-click close\nsleep 200\n", "") + END, possible_number),
    "redo_then_save": (TWO, OPEN + SCAN + HOLD + UNDO + REDO + SAVE + END, passed),
    "clean_after_apply": (TWO, OPEN + SCAN + HOLD + "red-open-confirm san\nsleep 300\nred-confirm ok\nsleep 800\nwait-idle 10000\nsleep 300\n" + SAVE + END, passed),
    "select_all_table": (TABLE, OPEN + "cmd CmdSelectAll\nsleep 500\ncmd CmdMarkSelection\nsleep 300\n" + APPLY + END, cells_gone),
    "status_after_save": (TWO, OPEN + SCAN + APPLY + END, status_is(True)),
    "undo_then_save": (TWO, OPEN + SCAN + HOLD + UNDO + "drag-pt 1 41 168 200 168\nwait-idle 5000\ncmd CmdHighlight\nsleep 300\nwait-idle 5000\n" + SAVE + END, undone_then_saved),
    "left_then_taken": (number_in_bookmark, OPEN + SCAN + "assert-pii hits 2\npii-row 2\nsleep 100\nassert-pii selected 1\n" + HOLD + SCAN + "dump-state second\nassert-pii selected 1\n" + HOLD + SAVE + END, left_then_taken),
    "undo_one_of_two": (TWO, OPEN + SCAN + "pii-row 2\nsleep 100\n" + HOLD + SCAN + HOLD + UNDO + SAVE + END, last_undone_then_saved),
    "repair_second_of_two": (TWO, OPEN + SCAN + "pii-row 2\nsleep 100\n" + HOLD + SCAN + HOLD + "red-test-leak 1 \"Resident %s end\"\nsleep 500\nwait-idle 5000\n" % B + SAVE + "dump-state failed\nvd-click fix\n"
                             "sleep 2000\nwait-idle 10000\nsleep 500\n" + END, second_repaired),
    "notes_fill_the_list": (OFFICE, OPEN + SCAN + "pii-row 0\nsleep 100\npii-row 2\nsleep 100\nassert-pii selected 1\n" + HOLD + "red-test-leak 9 \"Office 02-555-0199\"\nsleep 500\nwait-idle 5000\n" + SAVE + END, left_is_told),
    "failures_first": (many_findings, OPEN + "vd-feed report.json\nsleep 200\n" + END, failures_first),
    "ten_names": (NAMES, OPEN + SCAN + ADD_NAMES + END, every_name),
    "long_allow_list": (with_allow_list(TWO[:1] + [(40, 600, 12, "Office 02-555-0144 end")], ["02-555-%04d" % (100 + n) for n in range(45)]), OPEN + SCAN + END, allowed),
    "allow_list_full": (with_allow_list(TWO, ["02-555-%04d-%02d" % (n, n) for n in range(66)]), OPEN + SCAN + "pii-row 2 body\nsleep 100\npii-focus list\nkey Alt+Enter\nsleep 200\n"
                        "assert-notice \"자리가 없어\"\n" + END, no_room),
    "many_marks": (AGENT, OPEN + FIT + "cmd CmdMarkArea\n" + "".join("drag-pt 1 %d %d %d %d\n" % (40 + n % 27 * 20, 150 + n // 27 * 35, 55 + n % 27 * 20, 170 + n // 27 * 35) for n in range(405)) + "key Esc\nwait-idle 5000\n" + END, many_marks),
    "box_in_sight": (WIDE, OPEN + "zoom 150\ncmd CmdFirstPage\nwait-idle 5000\ncmd CmdEditText\nclick-pt 1 88 88\nsleep 200\nwait-idle 5000\ndump-state cut\ngoto 2\nwait-idle 5000\ntype \"Second\"\nsleep 200\nwait-idle 5000\n"
                     "dump-state typed\nkey Esc\nsleep 100\nkey Esc\nsleep 100\ncmd CmdFirstPage\nwait-idle 5000\ncmd CmdNote\nclick-pt 1 600 300\nsleep 300\ntype \"At the edge\"\nsleep 100\ndump-state note\nkey Esc\n" + END, box_in_sight),
    "page_out_before_save": (PAGES, OPEN + SCAN + "pii-row 4\nsleep 100\n" + HOLD + "org-open\nwait-idle 10000\norg-click 1\norg-cmd delete\norg-click 3\norg-cmd rotate-right\norg-save\nsleep 1500\nwait-idle 20000\n" + END,
                             went_along((["P2 ", "P3 ", "P4 %s" % B], ["P1", "234568", "P2 %s" % B]), kept=1)),
    "kept_line_edited": ([(40, 700, 12, "Resident %s end" % A), (40, 660, 12, "Copy %s end" % A)], OPEN + FIT + SCAN + "pii-row 1\nsleep 100\n" + HOLD + EDIT % ("The late resident %s end" % A) + SAVE +
                         "vd-click close\ncmd CmdSelectAll\nsleep 200\nwait-idle 5000\ncmd CmdCopy\nsleep 100\n" + END, kept_text),
    "repair_after_organiser": (PAGES, OPEN + SCAN + HOLD + "red-test-leak 3 \"Resident %s end\"\nsleep 500\nwait-idle 5000\n" % A + "org-open\nwait-idle 10000\norg-click 1\norg-cmd delete\norg-save\nsleep 1500\nwait-idle 20000\n"
                               "dump-state failed\nvd-click fix\nsleep 2500\nwait-idle 10000\nsleep 500\n" + END, right_page_repaired),
    "extract_as_shown": (two_files, OPEN + "org-open\nwait-idle 10000\norg-click 2\norg-cmd rotate-right\norg-click 3\norg-cmd delete\norg-cmd blank\norg-add b.pdf\nsleep 500\nwait-idle 10000\norg-key Ctrl+A\nsleep 100\n"
                         "org-extract-sel part.pdf\nsleep 800\nwait-idle 10000\n" + END, shown_is_extracted),
    "extract_is_checked": (PAGES, OPEN + SCAN + HOLD + "org-open\nwait-idle 10000\norg-click 2\norg-click 4 ctrl\norg-extract-sel part.pdf\nsleep 800\nwait-idle 10000\nred-test-leak 4 \"Resident %s end\"\nsleep 500\nwait-idle 5000\n" % A +
                           "org-extract-sel bad.pdf\nsleep 1000\nwait-idle 10000\n" + END, extract_is_checked),
    "search_keeps_keyboard": (PAGES, OPEN + SCAN + "dump-state first\npii-focus name\ntype \"Alice Example\"\nkey ENTER\nsleep 300\nwait-idle 10000\ntype \"Signed\"\nkey ENTER\nsleep 300\nwait-idle 10000\n" + END, keyboard_stays),
    "search_progress": (lambda p: make_pages(p, [[(40, 800 - 14 * k, 9, "Contract line %d.%d that takes some time to read 010-1234-%04d and more words" % (n, k, k)) for k in range(50)] for n in range(600)], (595, 842)),
                        OPEN + "cmd CmdPiiScan\nsleep 500\ndump-state mid\nwait-idle 30000\n" + END, progress_moves),
    "organiser_pressed_twice": (two_files, OPEN + "org-open\nwait-idle 10000\norg-click 2\norg-cmd rotate-right\nopen b.pdf\nsleep 300\nwait-idle 10000\ndump-state mid\nopen b.pdf\nsleep 300\nwait-idle 10000\n" + END, pressed_twice),
    "organiser_large_window": (lambda p: make_pages(p, [[(200, 400, 60, "P%d" % n)] for n in range(1, 201)]), OPEN + "org-open\nwait-idle 10000\norg-client 1900 1000\norg-size 0\nsleep 300\nwait-idle 20000\nsleep 300\n" + END, all_thumbnails),
    "organiser_fine_wheel": (lambda p: make_pages(p, [[(200, 400, 60, "P%d" % n)] for n in range(1, 61)]), OPEN + "org-open\nwait-idle 10000\norg-size 1\n" + "org-wheel -30\n" * 4 + "dump-state a\n" + "org-wheel 30 ctrl\n" * 3 +
                             "dump-state b\norg-wheel 30 ctrl\n" + END, fine_wheel),
    "status_other_file": (TWO, OPEN + SCAN + APPLY + "open other.pdf\nwait-idle 20000\nsleep 300\n" + END, status_is(False)),
}


def run_case(name, exe, runner, work: Path):
    page, script, check = CASES[name]
    d = work / name
    d.mkdir(parents=True)
    if callable(page):
        page(d / "in.pdf")
    else:
        make_pages(d / "in.pdf", page if isinstance(page[0], list) else [page])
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
    try:
        return name, check(d, json.loads(st.read_text("utf-8")))
    except (KeyError, IndexError, FileNotFoundError) as e:
        return name, ["the state has no %r" % (e,)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--jobs", type=int, default=4)
    ap.add_argument("--only", default="", help="only these cases, separated by commas")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-redact-ui-"))
    failed, names = 0, [n for n in CASES if not a.only or n in a.only.split(",")]
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.jobs)) as ex:
            for name, bad in ex.map(lambda n: run_case(n, Path(a.exe).resolve(), shlex.split(a.runner), work), names):
                failed += bool(bad)
                print("%-24s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)))
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
