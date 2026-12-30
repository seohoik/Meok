#!/usr/bin/env python3
"""t_hostile.py: one bad file does not hold the window or end the program (1.0.3).

    python3 tests/regress/t_hostile.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

The files are made here and are legal enough to open; a page that takes for ever, bookmarks or labels that go round in circles, 60 forms that all list each other. The window cases open one
with a script (--selftest-ui) and then do what a person would: open another file, search, save, go on to the next page, press OK in a dialog. The faults: an engine error that nothing catches, in each kind of work the engine thread
does. The other cases run meok-cli.exe, which has to be beside Meok.exe: each command ends, with an answer.
--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import json
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

TEXT = b"BT /F1 12 Tf 50 700 Td (ordinary text 010-1234-5678) Tj ET\n"
FORM = b"/Type /XObject /Subtype /Form /BBox [0 0 595 842]"
SLOW_DEEP = 7                                                                        # forms in forms: 1,000,000 lines of text
FONT = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"


def pdf(objs):
    """objs: number to body; a pair is a stream: (dictionary, data), packed when it is long."""
    out, off = bytearray(b"%PDF-1.7\n%\xe2\xe3\xcf\xd3\n"), {}
    for n in sorted(objs):
        off[n], b = len(out), objs[n]
        if isinstance(b, tuple):
            d, s = b
            if len(s) > 5000:
                d, s = d + b" /Filter /FlateDecode", zlib.compress(s, 6)
            b = b"<< %s /Length %d >>\nstream\n%s\nendstream" % (d, len(s), s)
        out += b"%d 0 obj\n%s\nendobj\n" % (n, b)
    x, m = len(out), max(objs)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (m + 1)
    out += b"".join((b"%010d 00000 n \n" % off[n]) if n in off else b"0000000000 00000 f \n" for n in range(1, m + 1))
    return bytes(out + b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (m + 1, x))


def page(content, res=b"", cat=b"", extra=None, before=0):
    """One page with this content; `before`: so many ordinary pages in front of it."""
    kids = b" ".join(b"%d 0 R" % (900000 + i) for i in range(before)) + b" 3 0 R"
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R %s >>" % cat, 2: b"<< /Type /Pages /Count %d /Kids [%s] >>" % (before + 1, kids),
            3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> %s >> >>" % res,
            4: (b"", content), 5: FONT, 6: (b"", TEXT)}
    for i in range(before):
        objs[900000 + i] = b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 6 0 R /Resources << /Font << /F1 5 0 R >> >> >>"
    objs.update(extra or {})
    return pdf(objs)


def nested_forms(before=0, deep=10, extra=None):
    """Ten forms, each of which draws the next one ten times: 10,000,000,000 lines of text."""
    e = {10 + i: (FORM + b" /Resources << /Font << /F1 5 0 R >> %s >>" % (b"/XObject << /N %d 0 R >>" % (11 + i) if i < deep - 1 else b""), b"/N Do " * 10 if i < deep - 1 else TEXT) for i in range(deep)}
    e.update(extra or {})
    return page(b"/N Do", b"/XObject << /N 10 0 R >>", extra=e, before=before)


MARKED = b"<< /Type /Annot /Subtype /Highlight /Rect [50 696 200 712] /QuadPoints [50 712 200 712 50 696 200 696] /C [1 1 0] /P %d 0 R >>"


def marked_forms():
    """An ordinary page, then the forms with a highlight on them: the list of comments shows the text under it, and that means reading the page."""
    return nested_forms(1, extra={3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> /XObject << /N 10 0 R >> >> /Annots [30 0 R] >>", 30: MARKED % 3})


def slow_second():
    """An ordinary page with a highlight, then a page that takes some seconds."""
    return nested_forms(1, SLOW_DEEP, {900000: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 6 0 R /Resources << /Font << /F1 5 0 R >> >> /Annots [30 0 R] >>", 30: MARKED % 900000})


def nested_masks():
    e = {}
    for i in range(40):
        e[10 + 2 * i] = b"<< /SMask << /S /Luminosity /G %d 0 R >> >>" % (11 + 2 * i)
        e[11 + 2 * i] = (FORM + b" /Group << /S /Transparency /CS /DeviceGray >> /Resources << /ExtGState << /G %d 0 R >> >>" % (12 + 2 * i if i < 39 else 5),
                         b"/G gs 0 0 595 842 re f /G gs 0 0 500 500 re f")
    return page(b"/G gs " + TEXT, b"/ExtGState << /G 10 0 R >>", extra=e)


def huge_path(before=0):
    """One shape with 400,000 corners: a single step for the engine, which nothing can stop."""
    return page(b"0 0 m " + b"".join(b"%d %d l " % (i * 7919 % 595, i * 104729 % 842) for i in range(400000)) + b"f*", before=before)


def shared_forms(n=60):
    """n forms that share one resource dictionary, which lists all of them."""
    e = {7: b"<< /Font << /F1 5 0 R >> /XObject << %s >> >>" % b" ".join(b"/X%d %d 0 R" % (i, 10 + i) for i in range(n))}
    for i in range(n):
        e[10 + i] = (FORM + b" /Resources 7 0 R", b"BT /F1 9 Tf 50 %d Td (row %d 010-1234-5678) Tj ET" % (800 - 12 * i, i))
    return page(b"".join(b"/X%d Do " % i for i in range(n)), b"/XObject << %s >>" % b" ".join(b"/X%d %d 0 R" % (i, 10 + i) for i in range(n)), extra=e)


def good(n=3):
    """Pages with text, bookmarks and labels: every kind of work for the engine thread."""
    return page(TEXT, before=n - 1, cat=b"/Outlines 8 0 R /PageLabels << /Nums [0 << /S /r >>] >>",
                extra={8: b"<< /First 9 0 R /Last 9 0 R /Count 1 >>", 9: b"<< /Title (start) /Parent 8 0 R /Dest [3 0 R /Fit] >>"})


FILES = {
    "forms": nested_forms, "masks": nested_masks, "path": huge_path, "shared": shared_forms, "good": good, "other": lambda: good(2),
    "second_page": lambda: nested_forms(before=1), "marked": marked_forms, "slow_second": slow_second,
    "labels": lambda: page(TEXT, cat=b"/PageLabels 10 0 R", extra={10: b"<< /Kids [11 0 R 11 0 R] >>", 11: b"<< /Kids [10 0 R 10 0 R] >>"}),
    "outline": lambda: page(TEXT, cat=b"/Outlines 10 0 R", extra={**{10 + i: b"<< /Title (x) /Parent %d 0 R /First %d 0 R /Last %d 0 R /Count 1 >>" % (9 + i if i else 10, 11 + i, 11 + i)
                                                                     for i in range(50000)}, 50010: b"<< /Title (end) /Parent 50009 0 R >>"}),
    "fonts": lambda: page(TEXT, extra={3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R %s >> >> >>"
                                       % b" ".join(b"/X%d %d 0 R" % (i, 10 + i) for i in range(20000)),
                                       **{10 + i: b"<< /Type /Font /Subtype /TrueType /BaseFont /Missing%d >>" % i for i in range(20000)}}),
    "bad_marks": lambda: page(TEXT, cat=b"/Outlines 8 0 R", extra={8: b"<< /First 9 0 R /Count 2 >>", 9: b"<< /Title (one) /Next 10 0 R >>", 10: b"<< /Title (two) /Parent 3 0 R /Prev 5 0 R >>"}),
    "cycle": lambda: pdf({1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Count 3 /Kids [3 0 R 7 0 R] >>", 7: b"<< /Type /Pages /Parent 2 0 R /Count 2 /Kids [8 0 R 2 0 R] >>",
                          3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
                          8: b"<< /Type /Page /Parent 7 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>", 4: (b"", TEXT), 5: FONT}),
    "gsave": lambda: page(b"q " * 2000000 + TEXT),
    "arrays": lambda: page(b"[" * 300000 + b"]" * 300000 + b" TJ " + TEXT),
}

END = "dump-state end\nquit\n"
HIGHLIGHT = "drag-pt 1 45 128 280 148\nsleep 300\ncmd CmdHighlight\nsleep 300\nwait-idle 5000\n"
GOOD = "open good.pdf\nwait-idle 8000\nassert-pages 3\n"


def content(path):
    """The bytes of the file and of every packed stream in it."""
    data = path.read_bytes() if path.exists() else b""
    parts, at = [data], 0
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        try:
            parts.append(zlib.decompressobj().decompress(data[at:].lstrip(b"\r\n")))
        except zlib.error:
            pass
    return b"\n".join(parts)


def works(st, title="good.pdf"):
    """What is wrong with the window after the bad file."""
    f, c, bad = st["frame"], st["canvas"], []
    if not f["title"].startswith(title):
        bad.append("the title is %r" % f["title"])
    if c["state"] != 2 or c["missing_visible"]:
        bad.append("the page is not drawn (state %s, missing %s)" % (c["state"], c["missing_visible"]))
    if f.get("handed_over"):
        bad.append("handed over")
    return bad


def chk_left(d, st):
    return works(st["end"]) + (["an engine error"] if st["end"]["render"].get("cut_off") else [])


def chk_handover(d, st):
    cl = st["end"]["home"]["spawn_command_lines"]
    bad = [] if st["end"]["frame"].get("handed_over") else ["not handed over"]
    if len(cl) != 1 or "good.pdf" not in cl[0] or "path.pdf" in cl[0]:
        bad.append("started: %r" % cl)
    if "--private" in "".join(cl):
        bad.append("private, and nobody asked for it")
    return bad


def chk_handover_private(d, st):
    cl = st["end"]["home"]["spawn_command_lines"]
    return [] if len(cl) == 1 and "--private" in cl[0] and "good.pdf" in cl[0] else ["started: %r" % cl]


def chk_save(d, st):
    b = (d / "copy.pdf").read_bytes() if (d / "copy.pdf").exists() else b""
    return [] if b.startswith(b"%PDF") and b"%%EOF" in b[-32:] else ["the copy has %d bytes" % len(b)]


def chk_find(d, st):
    f = st["mid"]["find"]
    return works(st["end"]) + ([] if f["hits"] >= 1 and f["current_page"] == 1 else ["the search: %s hits, on page %s" % (f["hits"], f["current_page"])])


def chk_faults(d, st):
    n = st["end"]["render"]["cut_off"]
    return works(st["end"]) + ([] if n == len(FAULTS) else ["%d of %d errors were met" % (n, len(FAULTS))])


def chk_fault_open(d, st):
    return works(st["end"]) + ([] if st["mid"]["canvas"]["pages"] == 0 and st["end"]["render"]["cut_off"] == 1 else ["pages %s, errors %s" % (st["mid"]["canvas"]["pages"], st["end"]["render"]["cut_off"])])


def chk_fault_save(d, st):
    return chk_save(d, st) + works(st["end"]) + ([] if st["end"]["render"]["cut_off"] == 1 else ["no error was met"]) + (["the save that failed left a file"] if (d / "lost.pdf").exists() else [])


def chk_unsaved(d, st):
    """A highlight, and then a save that an engine error cut off: the highlight is still unsaved, there is a recovery copy, and the next save has it."""
    m, bad = st["mid"], chk_fault_save(d, st)
    if not m["annot"]["dirty"]:
        bad.append("the window says that nothing is unsaved")
    if m["recovery"]["files"] != 1:
        bad.append("%s recovery copies" % m["recovery"]["files"])
    return bad + ([] if b"/Highlight" in content(d / "copy.pdf") else ["the next save has no highlight"])


def chk_org_fault(d, st):
    """The pages in another order, and a save that was cut off after they had been moved: the next save moves them once."""
    o = st["mid"]["organiser"]
    bad = [] if o["open"] and o["dirty"] else ["the page changes are gone from the screen"]
    return chk_save(d, st) + bad + (["the save that failed left a file"] if (d / "lost.pdf").exists() else []) + ([] if st["end"]["render"]["cut_off"] == 1 else ["no error was met"])


def chk_marked(d, st):
    a = st["end"]["annot"]
    rows = [r["text"] for r in a["panel"]["rows_text"]]
    return chk_save(d, st) + ([] if len(a["items"]) == 1 and a["items"][0]["text"] == "" and rows and rows[0] else ["the list: %s" % json.dumps(a["panel"]["rows_text"])[:200]])


def chk_in_view(d, st):
    e = st["end"]
    return works(e, "slow_second.pdf") + ([] if e["canvas"]["page"] == 2 else ["on page %s" % e["canvas"]["page"]]) + ([] if (d / "list.md").exists() else ["the comments were not exported"])


def chk_slow_notice(d, st):
    a, b = st["mid"]["frame"]["status_left"], st["end"]["frame"]["status_left"]
    return works(st["end"], "second_page.pdf") + ([] if a and a != b else ["on the bad page the status bar says %r, on the page after it %r" % (a, b)])


def chk_preview(d, st):
    return [] if st["end"]["annot"]["dirty"] and not st["end"]["dialogs"]["open"] else ["OK in the dialog still waits for the picture of the page"]


def chk_unchanged(d, st):
    return works(st["end"], "bad_marks.pdf") + (["reading the bookmarks changed the document"] if st["end"]["annot"].get("dirty") else [])


def leave(name):
    return [name, "good"], "open %s.pdf\nsleep 1500\n" % name + GOOD + END, chk_left


# the kinds of work of docthread.c (J_...) that a freshly opened document brings, and the search
FAULTS = {2: "", 3: "", 6: "", 7: "", 12: "", 14: "", 5: "find ordinary\n"}
WINDOW = {
    "leave_forms": leave("forms"), "leave_masks": leave("masks"), "leave_labels": leave("labels"), "leave_outline": leave("outline"), "leave_fonts": leave("fonts"),
    "handover": (["path", "good"], "open path.pdf\nsleep 1500\nopen good.pdf\nsleep 4500\n" + END, chk_handover),
    "handover_private": (["path", "good"], "open path.pdf\nsleep 1500\nopen-private good.pdf\nsleep 4500\n" + END, chk_handover_private),
    "quit_in_path": (["path"], "open path.pdf\nsleep 1500\n" + END, lambda d, st: []),
    "save_before_page": (["forms"], "open forms.pdf\nsleep 1000\nsave-as copy.pdf\nwait-file copy.pdf 9000\n" + END, chk_save),
    "find_before_page": (["second_page", "good"], "open second_page.pdf\nsleep 800\nfind ordinary\nsleep 3500\ndump-state mid\n" + GOOD + END, chk_find),
    "faults": (["good", "other"], "open other.pdf\nwait-idle 8000\n" + "".join("dt-fault %d\n%s%swait-idle 8000\nopen other.pdf\nwait-idle 8000\n" % (k, "open good.pdf\nwait-idle 8000\n", v) for k, v in FAULTS.items())
               + GOOD + END, chk_faults),
    "fault_open": (["good", "other"], "open other.pdf\nwait-idle 8000\ndt-fault 1\nopen good.pdf\nwait-idle 8000\ndump-state mid\n" + GOOD + END, chk_fault_open),
    "fault_save": (["good"], GOOD + "dt-fault 11\nsave-as lost.pdf\nsleep 500\nwait-idle 8000\nsave-as copy.pdf\nwait-file copy.pdf 8000\nwait-idle 8000\nopen good.pdf\nwait-idle 8000\n" + END, chk_fault_save),
    "fault_unsaved": (["good"], GOOD + HIGHLIGHT + "dt-fault 11\nsave-as lost.pdf\nsleep 500\nwait-idle 8000\nrec-tick\nrec-wait-written 8000\ndump-state mid\n"
                      + "save-as copy.pdf\nwait-file copy.pdf 8000\nwait-idle 8000\nopen good.pdf\nwait-idle 8000\n" + END, chk_unsaved),
    "fault_organiser": (["good"], GOOD + "org-open\nwait-idle 8000\norg-click 1\norg-cmd delete\norg-assert-dirty 1\ndt-fault 100\norg-save-as lost.pdf\nsleep 500\nwait-idle 8000\ndump-state mid\n"
                        + "org-save-as copy.pdf\nwait-file copy.pdf 8000\nsleep 500\nwait-idle 8000\nassert-pages 2\n" + END, chk_org_fault),
    "highlight_on_bad_page": (["marked"], "open marked.pdf\nsleep 1000\nsave-as copy.pdf\nwait-file copy.pdf 15000\nwait-idle 60000\nsleep 300\n" + END, chk_marked),
    "page_comes_into_view": (["slow_second"], "open slow_second.pdf\nsleep 700\ngoto 2\nsleep 100\nannot-export-to list.md\ncmd CmdAnnotExport\nsleep 500\nwait-idle 60000\n" + END, chk_in_view),
    "slow_page_left": (["second_page"], "open second_page.pdf\nsleep 500\ngoto 2\nsleep 8000\ndump-state mid\ngoto 1\nwait-idle 30000\n" + END, chk_slow_notice),
    "ok_before_preview": (["second_page"], "open second_page.pdf\nsleep 500\ngoto 2\nsleep 200\ncmd CmdWatermark\nsleep 300\ndlg-set text DRAFT\ndlg-preview\nsleep 2500\ndlg-preview\nsleep 200\ndlg-click ok\nsleep 3000\n"
                          + END, chk_preview),
    "marks_not_a_change": (["bad_marks"], "open bad_marks.pdf\nwait-idle 8000\n" + END, chk_unchanged),
}


def cli_shared(run):
    bad = []
    for a in (["text", "shared.pdf"], ["redact", "shared.pdf", "--pii", "phone", "-o", "red.pdf"], ["compress", "shared.pdf", "-o", "small.pdf"], ["verify", "red.pdf", "--expect-gone", "010-1234-5678"]):
        code, doc = run(a)
        if code != 0 or not doc or not doc.get("ok"):
            bad.append("%s: exit code %s, %s" % (a[0], code, str(doc)[:160]))
    return bad


def cli_verify_cycle(run):
    """A page tree in a circle: the check cannot be finished. Before, the program ended without a word."""
    code, doc = run(["verify", "cycle.pdf", "--expect-gone", "zzz"])
    s = json.dumps(doc)
    return [] if doc and '"passed": false' in s and "not checked completely" in s else ["exit code %s, %s" % (code, s[:200])]


def cli_answers(run):
    """Files that are nested deeper than the engine goes: an answer in time, whatever it is."""
    bad = []
    for f in ("gsave", "arrays", "cycle", "outline", "labels"):
        for a in (["info", f + ".pdf"], ["text", f + ".pdf"], ["render", f + ".pdf", "--page", "1", "--dpi", "36", "-o", f + ".png"]):
            code, doc = run(a)
            if code not in (0, 3, 5) or not doc:
                bad.append("%s: exit code %s, %s" % (" ".join(a[:2]), code, str(doc)[:100]))
    return bad


CLI = {"cli_shared_forms": (["shared"], cli_shared), "cli_verify_cycle": (["cycle"], cli_verify_cycle), "cli_answers": (["gsave", "arrays", "cycle", "outline", "labels"], cli_answers)}


def run_case(name, exe, runner, work):
    d = Path(tempfile.mkdtemp(prefix=name + "-", dir=work))
    d.chmod(0o777)
    names = (WINDOW.get(name) or CLI.get(name))[0]
    for n in names:
        (d / (n + ".pdf")).write_bytes(FILES[n]())
    if name in CLI:
        def run(args):
            try:
                r = subprocess.run(runner + [str(exe.with_name("meok-cli.exe"))] + args, cwd=d, stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
            except subprocess.TimeoutExpired:
                return "none after 30 s", None
            try:
                return r.returncode, json.loads(r.stdout.decode("utf-8", "replace"))
            except ValueError:
                return r.returncode, None
        run.dir = d
        return name, CLI[name][1](run)
    _, script, check = WINDOW[name]
    (d / "script.txt").write_text(script, "utf-8")
    p = subprocess.Popen(runner + [str(exe), "--selftest-ui", "script.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"], cwd=d, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.monotonic()
    try:
        code = p.wait(120)
    except subprocess.TimeoutExpired:
        p.kill()
        return name, ["the program did not end"]
    states = {q.stem: json.loads(q.read_text("utf-8")) for q in (d / "out").glob("*.json") if q.stem in ("mid", "end")}
    if code != 0 or "end" not in states:
        res = d / "out" / "result.json"
        return name, ["exit status %s after %.0f s: %s" % (code, time.monotonic() - t0, res.read_text("utf-8")[:400] if res.exists() else "no result file")]
    return name, check(d, states)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-hostile-"))
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda n: run_case(n, Path(a.exe).resolve(), shlex.split(a.runner), work), a.only.split(",") if a.only else list(WINDOW) + list(CLI)):
                failed += bool(bad)
                print("%-28s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)), flush=True)
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
