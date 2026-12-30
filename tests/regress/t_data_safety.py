#!/usr/bin/env python3
"""t_data_safety.py: work that is not saved yet, while something else is going on (1.0.1).

    python3 tests/regress/t_data_safety.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

Each case drives the real window with one script or, where the program ends in between, with several (--selftest-ui). Another file is opened, the window is closed, a mark is drawn or
Ctrl+S is pressed while a redaction is applied; a recovery copy is put off with "later"; Windows shuts down; the organiser is closed during its own save, a dialog while it works. 1.1: the
document is saved, closed or replaced while a note or a line of text is being typed, or while a change has not been made yet; the list of recent files cannot be read for a moment. Then the
files are looked at.
--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

import t_hostile

NUMBER = b"900101-1234568"                                                           # made up
KILLED = 137


def make_pdf(path: Path, pages=3, number=NUMBER):
    objs = ["<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Count %d /Kids [%s] >>" % (pages, " ".join("%d 0 R" % (4 + 2 * i) for i in range(pages))),
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    for i in range(pages):
        text = "Resident %s end" % number.decode() if i == 0 else "Page %d" % (i + 1)
        body = "BT /F1 12 Tf 40 240 Td (%s) Tj ET" % text
        objs.append("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % (5 + 2 * i))
        objs.append("<< /Length %d >>\nstream\n%s\nendstream" % (len(body), body))
    out, off = b"%PDF-1.7\n", []
    for n, o in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, o.encode("latin-1"))
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    path.write_bytes(out)


def content(path: Path):
    """The bytes of the file and of every compressed stream in it; empty when there is no such file."""
    if not path.exists():
        return b""
    data = path.read_bytes()
    parts, at = [data], 0
    while (at := data.find(b"stream", at)) >= 0:
        at += 6
        try:
            parts.append(zlib.decompressobj().decompress(data[at:].lstrip(b"\r\n")))
        except zlib.error:
            pass
    return b"\n".join(parts)


OPEN = "settings-set SaveNoticeShown 1\nopen in.pdf\nwait-idle 20000\nsleep 200\n"
SELECT = "drag-pt 1 30 45 260 70\nsleep 300\n"


def edit(cmd):
    return SELECT + "cmd %s\nsleep 300\nwait-idle 5000\n" % cmd


MARK = SELECT + "cmd CmdMarkSelection\nsleep 300\n"
CONFIRM = "cmd CmdRedactApply\nsleep 300\nred-confirm-set target out.pdf\nred-confirm ok\n"
SLOW = "red-apply-delay 1500\n" + CONFIRM + "sleep 400\n"                           # from here the redaction is being applied for about a second
DONE = "wait-file out.pdf 20000\nwait-idle 10000\nsleep 700\n"
END = "dump-state end\nquit\n"
SNAP = "rec-tick\nrec-wait-written 10000\n"
KILL = "rec-kill %d\n" % KILLED
OFFER = OPEN + "rec-wait-offer 10000\nsleep 200\n"
LATER = OFFER + "dlg-click cancel\nsleep 200\n"
RECOVER = OFFER + "dlg-click ok\nsleep 500\nwait-idle 10000\nsleep 300\n"
CRASHED = OPEN + edit("CmdHighlight") + SNAP + KILL                                  # a highlight that only the recovery copy holds


def redacted(d):
    c = content(d / "out.pdf")
    if not c:
        return ["the redacted file was not written"]
    return ["the redacted file still holds the number"] if NUMBER in c else []


def original_same(d):
    return [] if (d / "in.pdf").read_bytes() == (d / "in.before").read_bytes() else ["THE ORIGINAL WAS CHANGED"]


def window_on(st, name):
    p = os.path.basename((st["frame"].get("path") or "").replace("\\", "/"))
    return [] if p == name else ["the window is on %r, not on %s" % (p, name)]


def chk_asked(d, st):
    return redacted(d) + original_same(d) + window_on(st["end"], "out.pdf") + ([] if st["end"]["redact"].get("stop_asked") == 1 else ["nobody was asked"])


def chk_given_up(d, st):
    return original_same(d) + window_on(st["end"], "other.pdf") + (["a redaction that was given up was saved"] if (d / "out.pdf").exists() else [])


def chk_mark(d, st):
    n = len(st["mid"]["redact"]["marks"])
    return redacted(d) + ([] if n == 1 else ["%d mark(s) during the redaction: one of them is never applied" % n])


def chk_tick(d, st):
    a, b = st["before"]["redact"]["panel"], st["mid"]["redact"]["panel"]
    return redacted(d) + ([] if a["selected"] == b["selected"] else ["the list says %s of the item, which is being redacted" % b["selected"]])


def chk_redacted(d, st):
    return redacted(d) + original_same(d)


def chk_later(d, st):
    c = content(d / "rec.pdf")
    return ([] if b"/Highlight" in c else ["the copy that was put off is gone"]) + original_same(d)


def chk_later_saved(d, st):
    c, o = content(d / "rec.pdf"), content(d / "in.pdf")
    bad = [] if b"/Highlight" in c and b"/Underline" not in c else ["the copy that was put off is gone"]
    bad += [] if b"/Underline" in o and b"/Highlight" not in o else ["the file that was saved later is not as it was saved"]
    return bad + ([] if st["end"]["recovery"]["files"] == 0 else ["the copy is still there after it was saved"])


def chk_two(d, st):
    c, e = content(d / "rec.pdf"), content(d / "rec2.pdf")
    bad = [] if b"/Underline" in c and b"/Highlight" not in c else ["the newer copy was not the first one"]
    return bad + ([] if b"/Highlight" in e and b"/Underline" not in e else ["the older copy is gone"])


def chk_discard(d, st):
    return [] if st["end"]["recovery"]["files"] == 0 and st["end"]["recovery"]["offers"] == 2 else ["%d file(s) left after %d question(s)" % (st["end"]["recovery"]["files"], st["end"]["recovery"]["offers"])]


def chk_wiped(d, st):
    left = [p.name for p in d.rglob("*.mkrec")]
    c = content(d / "in.pdf")
    return (["a recovery copy with what was removed is still there: %s" % left] if left else []) + (["the original was not overwritten"] if NUMBER in c else [])


def chk_session(d, st):
    c = content(d / "rec.pdf")
    bad = [] if b"/Highlight" in c else ["the highlight of the session that ended is gone"]
    return bad + ([] if b"typed just now" in c else ["the text that was open is gone"])


def chk_plan(d, st):
    o = st["mid"]["organiser"]
    return [] if o["open"] and o["dirty"] else ["the page changes are gone"]


def chk_org_saved(d, st):
    m, e = st["mid"]["organiser"], st["end"]
    bad = [] if m["open"] and m["saving"] else ["the organiser was closed during its save"]
    return bad + window_on(e, "in.pdf") + ([] if b"/Rotate 90" in content(d / "in.pdf") else ["the page change was not saved"])


def chk_org_failed(d, st):
    e = st["end"]["organiser"]
    return [] if e["open"] and e["dirty"] else ["the save failed, and the page changes went with the organiser"]


def chk_handed_recover(d, st):
    """The question about the recovery copy is answered while the engine is lost in a page: the Meok that takes over is told to open the copy."""
    cl = st["end"]["home"]["spawn_command_lines"]
    return [] if len(cl) == 1 and "--recover" in cl[0] and "stuck.pdf" in cl[0] else ["started: %r" % cl]


def chk_other(d, st):
    c = st["end"]["canvas"]
    return window_on(st["end"], "other.pdf") + ([] if c["state"] == 2 and c["missing_visible"] == 0 else ["the page is not drawn (state %s, missing %s)" % (c["state"], c["missing_visible"])])


def chk_history(d, st):
    a, b, c = (st[k]["history"]["entries"] for k in ("before", "mid", "end"))
    return [] if a == 1 and b == 1 and c == 2 else ["%d recent files, %d while the list could not be read, %d afterwards" % (a, b, c)]


def chk_dirty(d, st):
    return [] if st["end"]["annot"]["dirty"] else ["the window says that nothing is unsaved: the new title goes without a question"]


def typed(p, text=b"typed just now"):
    return [] if text in content(p) else ["%s does not hold the text that was open" % p.name]


def chk_left_open(d, st):
    """A text is open or a change is under way, and the document is closed or another one opened: the change is made first, and the person is asked."""
    a, f = st["end"]["annot"], st["end"]["frame"]
    bad = [] if a["discard_asked"] == 1 else ["nobody was asked about the last change"]
    if "mid" in st and (st["mid"]["annot"]["discard_asked"] or any(w in st["mid"]["frame"]["status_left"] for w in ("넣었습니다", "added"))):
        bad.append("before the change was made the window said %r" % st["mid"]["frame"]["status_left"])
    return bad + ([] if os.path.basename((f.get("path") or "").replace("\\", "/")) in ("", "other.pdf") else ["the window is still on %s" % f["path"]])


def chk_refused_line(d, st):
    t = st["end"]["annot"]["textedit"]
    return window_on(st["end"], "in.pdf") + ([] if t["box_open"] and "far too long" in t["box"]["text"] else ["the text is gone"])


def chk_told_unsaved(d, st):
    """The command writes a new file from the one on the disk: it says that the document has to be saved first."""
    e = st["end"]
    return [] if not e["dialogs"]["kind"] and e["annot"]["dirty"] and any(w in e["frame"]["status_left"] for w in ("먼저 저장", "Save first")) else ["the text that was open would not be in the new file: %r" % e["frame"]["status_left"]]


def chk_syllable(d, st):
    t = [i["contents"] for i in st["end"]["annot"]["items"]]
    return ([] if t == ["메모한"] and not st["end"]["annot"]["dirty"] else ["the notes are %r" % t]) + typed(d / "in.pdf", "메모한".encode("utf-16-be").hex().upper().encode())


# a search holds the document for a second, so that the new title is still on its way when the next line runs
TITLE = "cmd CmdDocInfo\nsleep 500\ndlg-set title \"New title\"\npii-delay 1200\ncmd CmdPiiScan\nsleep 100\ndlg-click ok\n"
PLAN = "org-open\nwait-idle 10000\norg-click 2\norg-cmd rotate-right\norg-assert-dirty 1\n"
NOTE = "cmd CmdNote\nclick-pt 1 200 200\nsleep 200\ntype \"typed just now\"\n"
LINE = "cmd CmdEditText\nclick-pt 2 45 57\nwait-idle 5000\nassert-te open\n"                  # the first word of page 2; what is typed gets a font of its own, /MkF1
SAVED = "sleep 1000\nwait-idle 10000\nsleep 300\n" + END
CHANGE = "click-pt 1 188 208 2\nsleep 200\ntype \"typed later\"\n"                       # the note of NOTE again, with a double click
ORG_CLOSE = "org-close-box\norg-close-box\ncmd CmdClose\ncmd CmdQuit\nopen other.pdf\nsleep 200\ndump-state mid\n"       # every way out, twice where the second time means "discard"

# name: (scripts, check); a script that ends with rec-kill is a crash
CASES = {
    "open_during_apply": ([OPEN + MARK + "red-stop-answer no\n" + SLOW + "open other.pdf\n" + DONE + END], chk_asked),
    "close_during_apply": ([OPEN + MARK + "red-stop-answer no\n" + SLOW + "cmd CmdClose\n" + DONE + END], chk_asked),
    "quit_during_apply": ([OPEN + MARK + "red-stop-answer no\n" + SLOW + "cmd CmdQuit\n" + DONE + END], chk_asked),
    "open_and_give_up": ([OPEN + MARK + "red-stop-answer yes\n" + SLOW + "open other.pdf\nwait-idle 20000\nsleep 1500\n" + END], chk_given_up),
    "mark_during_apply": ([OPEN + "cmd CmdMarkArea\nsleep 100\n" + SELECT + SLOW + "drag-pt 2 30 45 160 70\nsleep 100\ndump-state mid\n" + DONE + END], chk_mark),
    "tick_during_apply": ([OPEN + "cmd CmdPiiScan\nsleep 200\nwait-idle 10000\nsleep 200\ndump-state before\n" + SLOW + "pii-row 1\nsleep 100\ndump-state mid\n" + DONE + END], chk_tick),
    "save_during_apply": ([OPEN + edit("CmdHighlight") + MARK + SLOW + "cmd CmdSave\n" + DONE + END], chk_redacted),
    "undo_during_apply": ([OPEN + edit("CmdHighlight") + MARK + SLOW + "cmd CmdUndo\n" + DONE + END], chk_redacted),
    "later_then_crash": ([CRASHED, LATER + edit("CmdUnderline") + SNAP + "quit\n", RECOVER + "save-as rec.pdf\nwait-file rec.pdf 20000\nwait-idle 10000\n" + END], chk_later),
    "later_then_save": ([CRASHED, LATER + edit("CmdUnderline") + "cmd CmdSave\nsleep 700\nwait-idle 10000\nquit\n",
                         RECOVER + "cmd CmdSave\nsleep 500\nwait-idle 10000\nsave-as rec.pdf\nwait-file rec.pdf 20000\nwait-idle 10000\nsleep 500\n" + END], chk_later_saved),
    "later_twice": ([CRASHED, LATER + edit("CmdUnderline") + SNAP + KILL, RECOVER + "save-as rec.pdf\nwait-file rec.pdf 20000\nwait-idle 10000\nquit\n",
                     RECOVER + "save-as rec2.pdf\nwait-file rec2.pdf 20000\nwait-idle 10000\n" + END], chk_two),
    "later_twice_delete": ([CRASHED, LATER + edit("CmdUnderline") + SNAP + KILL, OFFER + "dlg-click discard\nsleep 500\nwait-idle 10000\nrec-wait-offer 10000\ndlg-click discard\nsleep 500\nwait-idle 10000\n" + END], chk_discard),
    "later_then_redact": ([CRASHED, LATER + MARK + "cmd CmdRedactApply\nsleep 300\nred-confirm-set overwrite 1\nred-confirm ok\nsleep 1500\nwait-idle 10000\nsleep 500\nquit\n"], chk_wiped),
    "dialog_closed_working": ([OPEN + TITLE + "dlg-click cancel\nsleep 1800\nwait-idle 10000\nsleep 300\n" + END], chk_dirty),
    "close_then_open": ([OPEN + "dt-hold 1200\nsleep 100\ncmd CmdClose\nopen other.pdf\nsleep 2500\nwait-idle 9000\n" + END], chk_other),
    "history_not_readable": ([OPEN + "cmd CmdClose\nwait-idle 5000\ndump-state before\nread-fail history\nopen other.pdf\nwait-idle 9000\nsleep 300\ncmd CmdClose\nwait-idle 9000\nsleep 300\ndump-state mid\n"
                              "read-fail off\nsleep 5000\nopen other.pdf\nwait-idle 9000\nsleep 300\nwait-idle 9000\n" + END], chk_history),
    "note_then_close": ([OPEN + NOTE + "cmd CmdClose\n" + SAVED], chk_left_open),
    "note_then_open": ([OPEN + NOTE + "open other.pdf\n" + SAVED], chk_left_open),
    "note_then_save": ([OPEN + NOTE + "cmd CmdSave\n" + SAVED], lambda d, st: typed(d / "in.pdf")),
    "note_then_save_as": ([OPEN + edit("CmdHighlight") + NOTE + "save-as new.pdf\n" + SAVED], lambda d, st: typed(d / "new.pdf") + original_same(d) + window_on(st["end"], "new.pdf")),
    "note_then_ctrl_s": ([OPEN + NOTE + "key Ctrl+S\n" + SAVED], lambda d, st: typed(d / "in.pdf")),
    "note_open_syllable": ([OPEN + NOTE + "annot-ime \"메모한\"\ncmd CmdSave\n" + SAVED], chk_syllable),
    "note_changed_then_save": ([OPEN + edit("CmdHighlight") + NOTE + "key Ctrl+Enter\nwait-idle 5000\ncmd CmdSave\nsleep 700\nwait-idle 10000\n" + CHANGE + "cmd CmdSave\n" + SAVED], lambda d, st: typed(d / "in.pdf", b"typed later")),
    "note_changed_during_save": ([OPEN + edit("CmdHighlight") + NOTE + "key Ctrl+Enter\nwait-idle 5000\nclick-pt 1 60 57\ncmd CmdAnnotDelete\nwait-idle 5000\ndt-hold 1000\ncmd CmdSave\n" + CHANGE + "key Ctrl+Enter\nsleep 1500\nwait-idle 10000\ncmd CmdSave\n" + SAVED],
                                 lambda d, st: typed(d / "in.pdf", b"typed later")),                    # the highlight goes, so the note has another number after the save
    "note_then_compress": ([OPEN + NOTE + "cmd CmdCompress\n" + SAVED], chk_told_unsaved),
    "line_then_close": ([OPEN + LINE + "type Leaf\ncmd CmdClose\n" + SAVED], chk_left_open),
    "line_then_save": ([OPEN + edit("CmdHighlight") + LINE + "type Leaf\ncmd CmdSave\n" + SAVED], lambda d, st: typed(d / "in.pdf", b"/MkF1")),
    "line_too_long_then_quit": ([OPEN + LINE + "type \"" + "far too long " * 12 + "\"\ncmd CmdQuit\n" + SAVED], chk_refused_line),
    "change_under_way_then_close": ([OPEN + SELECT + "dt-hold 1500\ncmd CmdHighlight\ncmd CmdClose\nsleep 700\ndump-state mid\n" + SAVED], chk_left_open),
    "change_takes_long": ([OPEN + SELECT + "dt-hold 7000\ncmd CmdHighlight\ncmd CmdClose\nsleep 2000\ndump-state mid\nsleep 1600\n" + END], chk_left_open),
    "session_ends_dialog": ([OPEN + TITLE + "rec-session query\nassert-rec end_answer 1\n" + KILL, OFFER + "dlg-click ok\nsleep 500\nwait-idle 10000\nsleep 300\n" + END], chk_dirty),
    "recover_handed_over": ([(OPEN + edit("CmdHighlight") + SNAP + KILL).replace("in.pdf", "stuck.pdf"), OPEN.replace("in.pdf", "stuck.pdf") + "rec-wait-offer 10000\ngoto 12\nsleep 1500\ndlg-click ok\nsleep 4500\n" + END], chk_handed_recover),
    "session_ends": ([OPEN + edit("CmdHighlight") + "cmd CmdNote\nclick-pt 1 200 200\nsleep 200\ntype \"typed just now\"\nrec-session query\nassert-rec end_answer 1\nrec-session end\n" + KILL,
                      RECOVER + "save-as rec.pdf\nwait-file rec.pdf 20000\nwait-idle 10000\n" + END], chk_session),
    "session_ends_updater": ([OPEN + edit("CmdHighlight") + "cmd CmdNote\nclick-pt 1 200 200\nsleep 200\ntype \"typed just now\"\nrec-session query\nrec-session end closeapp\n",
                              RECOVER + "save-as rec.pdf\nwait-file rec.pdf 20000\nwait-idle 10000\n" + END], chk_session),
    "session_waits_for_pages": ([OPEN + PLAN + "rec-session query\nassert-rec end_answer 0\nrec-session cancel\ndump-state mid\norg-cmd close\norg-cmd close\n" + END], chk_plan),
    "session_waits_for_redaction": ([OPEN + MARK + SLOW + "rec-session query\nassert-rec end_answer 0\nrec-session cancel\n" + DONE + END], chk_redacted),
    "session_nothing_unsaved": ([OPEN + "rec-session query\nassert-rec end_answer 1\nassert-rec files 0\n" + END], lambda d, st: original_same(d)),
    "organiser_close_saving": ([OPEN + PLAN + "org-save-delay 1500\norg-save\n" + ORG_CLOSE + "sleep 2500\nwait-idle 10000\nsleep 500\n" + END], chk_org_saved),
    "organiser_close_failing": ([OPEN + PLAN + "org-save-delay 1500\norg-save-as other.pdf\n" + ORG_CLOSE + "sleep 2500\nwait-idle 10000\nsleep 500\n" + END], chk_org_failed),
}


def run_case(name, exe, runner, work: Path):
    scripts, check = CASES[name]
    d = work / name
    d.mkdir(parents=True)
    make_pdf(d / "in.pdf")
    make_pdf(d / "other.pdf", 1, b"no number")
    shutil.copyfile(d / "in.pdf", d / "in.before")
    if any("stuck.pdf" in s for s in scripts):
        (d / "stuck.pdf").write_bytes(t_hostile.huge_path(11))
    for i, script in enumerate(scripts):
        out = "out%d" % i
        (d / "script.txt").write_text(script, encoding="utf-8")
        cmd = runner + [str(exe), "--selftest-ui", "script.txt", "--out", out, "--base", ".", "--test-profile-dir", "prof"]
        try:
            r = subprocess.run(cmd, cwd=d, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            return name, ["run %d did not end within 120 s" % (i + 1)]
        res = d / out / "result.json"
        killed = script.endswith(KILL)
        if killed != (r.returncode == KILLED) or (not killed and r.returncode != 0):
            return name, ["run %d: exit status %d: %s" % (i + 1, r.returncode, (res.read_text("utf-8") if res.exists() else r.stderr.decode("utf-8", "replace"))[:400])]
    states = {p.stem: json.loads(p.read_text("utf-8")) for p in (d / out).glob("*.json") if p.stem in ("before", "mid", "end")}
    if "dump-state end" in script and "end" not in states:
        return name, ["the program ended before the script did"]
    return name, check(d, states)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-data-safety-"))
    names = a.only.split(",") if a.only else list(CASES)
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda n: run_case(n, Path(a.exe).resolve(), shlex.split(a.runner), work), names):
                failed += bool(bad)
                print("%-28s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)), flush=True)
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
