#!/usr/bin/env python3
"""t_limits.py: long lists, large pages and many files are done or refused, and never cut short without a word (1.0.3).

    python3 tests/regress/t_limits.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

The command line (meok-cli.exe beside Meok.exe): page lists, rotations and annotation requests that are longer than the buffers of 1.0.2. The window: a page whose bitmap would be larger
than 1 GB, thumbnails far from the current page, and more files than the page organiser takes at once. 1.1: pages of other sizes than the first, thousands of comments, the bitmaps of a large
zoom, long page labels, a hidden toolbar, a screen whose scaling changes while a dialog is open.
--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import json
import re
import sys
import zlib

import t_hostile
from t_hostile import FONT, TEXT, page, pdf


def many_pages(n, box=b"0 0 595 842", first=b"0 0 595 842", cat=b""):
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R %s >>" % cat, 2: b"<< /Type /Pages /Count %d /Kids [%s] >>" % (n, b" ".join(b"%d 0 R" % (10 + i) for i in range(n))), 4: (b"", TEXT), 5: FONT}
    for i in range(n):
        objs[10 + i] = b"<< /Type /Page /Parent 2 0 R /MediaBox [%s] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>" % (box if i else first)
    return pdf(objs)


FILES = {
    "hundred": lambda: many_pages(100), "many": lambda: many_pages(200), "one": lambda: page(TEXT),
    "mixed": lambda: many_pages(40, b"0 0 842 595"),                                                                         # a cover, then pages that lie on their side
    "comments": lambda: marked_pages(750, 4),
    "labels": lambda: many_pages(30, cat=b"/PageLabels << /Nums [0 << /P (%s) /S /D >>] >>" % LABEL.encode()),
    "words": lambda: page(b"BT /F1 8 Tf 9 TL 40 800 Td " + b"".join(b"(again and again) ' " for _ in range(85)) + b"ET"),       # the word 85 times twice: 170 places
    "plan_page": lambda: page(b"BT /F1 12 Tf 500 5000 Td (corner) Tj ET 0 0 1 rg 0 0 9000 9000 re f").replace(b"/MediaBox [0 0 595 842]", b"/MediaBox [0 0 9000 9000]"),
}


def cli_text_pages(run):
    want = list(range(1, 100, 2)) + [100]
    code, doc = run(["text", "hundred.pdf", "--summary", "--pages", ",".join(map(str, want))])
    got = [p["page"] for p in (doc or {}).get("pages", [])]
    return [] if code == 0 and got == want else ["exit code %s, %d of %d pages" % (code, len(got), len(want))]


def cli_rotate(run):
    spec = ";".join("%d:90" % p for p in range(1, 101))
    code, doc = run(["pages", "hundred.pdf", "--rotate", spec, "-o", "turned.pdf"])
    code2, doc2 = run(["info", "turned.pdf"])
    data = (run.dir / "turned.pdf").read_bytes() if (run.dir / "turned.pdf").exists() else b""
    n = data.count(b"/Rotate 90")
    for m in re.finditer(rb"stream\r?\n(.*?)\r?\nendstream", data, re.S):                # the page objects are in packed object streams
        try:
            n += zlib.decompress(m.group(1)).count(b"/Rotate 90")
        except zlib.error:
            pass
    bad = [] if code == 0 and code2 == 0 and n == 100 else ["exit codes %s and %s, %d of 100 pages are turned" % (code, code2, n)]
    code, doc = run(["pages", "hundred.pdf", "--rotate", ";".join([spec] * 20), "-o", "never.pdf"])
    if code != 1 or "too long" not in json.dumps(doc) or (run.dir / "never.pdf").exists():
        bad.append("a list that is too long: exit code %s, %s" % (code, str(doc)[:120]))
    return bad


def cli_every_place(run):
    code, doc = run(["annots", "words.pdf", "add", "--type", "highlight", "--page", "1", "--find", "again", "--occurrence", "all", "-o", "marked.pdf"])
    _, after = run(["annots", "marked.pdf"])
    n = json.dumps(after).count('"Highlight"')
    return [] if code == 0 and n == 170 else ["exit code %s, %d of 170 places" % (code, n)]


def cli_long_plan(run):
    """A text of 5,000 letters is written whole; one that the program has no room for is refused."""
    bad = []
    for name, letters, want in (("fits", 5000, 0), ("too_long", 20000, 1)):
        (run.dir / (name + ".json")).write_text(json.dumps([{"op": "add", "type": "note", "page": 1, "at": [50, 50], "text": "x" * letters + "END"}]), "utf-8")
        code, doc = run(["annots", "one.pdf", "--plan", name + ".json", "-o", name + ".pdf"])
        whole = "x" * letters + "END" in json.dumps(run(["annots", name + ".pdf"])[1])
        if code != want or whole != (want == 0):
            bad.append("%s: exit code %s, the text is %s: %s" % (name, code, "whole" if whole else "not whole", str(doc)[:120]))
    return bad


def chk_large(d, st):
    c = st["end"]["canvas"]
    bad = [] if c["missing_visible"] == 0 and st["end"]["render"]["failed"] == 0 else ["missing %s, failed %s" % (c["missing_visible"], st["end"]["render"]["failed"])]
    if c["page1_w_px"] * c["page1_h_px"] * 4 < 1e9:
        bad.append("the page is only %d x %d" % (c["page1_w_px"], c["page1_h_px"]))
    if c["cache"]["mib"] > 200:
        bad.append("%s MiB of bitmaps" % c["cache"]["mib"])
    return bad


def chk_thumbs(d, st):
    s = st["end"]["sidebar"]
    bad = [] if s["visible_thumbs_wanted"] > 0 and s["visible_thumbs_ready"] == s["visible_thumbs_wanted"] else ["%s of %s thumbnails" % (s["visible_thumbs_ready"], s["visible_thumbs_wanted"])]
    if s["current_page"] != 1 or s["first_row"] < 60 or s["thumb_cache_mib"] < 0.8 * s["thumb_cache_budget_mib"]:
        bad.append("the test did not get far: page %s, rows from %s, %.1f MiB" % (s["current_page"], s["first_row"], s["thumb_cache_mib"]))
    return bad


def chk_files(d, st):
    a, b = st["mid"]["organiser"], st["end"]["organiser"]
    bad = [] if a["pages"] == 1 and a["message_is_error"] and "16" in a["message"] else ["20 files: %s pages, %r" % (a["pages"], a["message"])]
    return bad + ([] if b["pages"] == 17 else ["16 files: %s pages, %r" % (b["pages"], b["message"])])


def chk_mixed(d, st):
    """The page that was gone to stays, on the screen and in the side pane, when the sizes of the pages before it turn out to be other ones."""
    bad = []
    for k in ("mid", "end"):
        c, s = st[k]["canvas"], st[k]["sidebar"]
        if c["page"] != 30 or c["cur_page_top_px"] != 8 or not s["first_row"] <= 30 <= s["last_row"]:
            bad.append("%s: page %s, %s pixels below the top, rows %s to %s" % (k, c["page"], c["cur_page_top_px"], s["first_row"], s["last_row"]))
    return bad


def marked_pages(n, marks):
    """Pages of text, each with some highlights: the list of comments shows the text under them, so every page is read for it."""
    kids, objs = b" ".join(b"%d 0 R" % (10 + i) for i in range(n)), {1: b"<< /Type /Catalog /Pages 2 0 R >>", 5: FONT}
    objs[2] = b"<< /Type /Pages /Count %d /Kids [%s] >>" % (n, kids)
    objs[4] = (b"", b"".join(b"BT /F1 11 Tf 50 %d Td (line %d of a page with some words in it) Tj ET\n" % (800 - 14 * k, k) for k in range(54)))
    for i in range(n):
        ids = [10 + n + i * marks + k for k in range(marks)]
        objs[10 + i] = b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> /Annots [%s] >>" % b" ".join(b"%d 0 R" % x for x in ids)
        for k, x in enumerate(ids):
            y = 795 - 14 * k
            objs[x] = b"<< /Type /Annot /Subtype /Highlight /Rect [50 %d 200 %d] /QuadPoints [50 %d 200 %d 50 %d 200 %d] /C [1 1 0] /P %d 0 R >>" % (y, y + 14, y + 14, y + 14, y, y, 10 + i)
    return pdf(objs)


def chk_comments(d, st):
    """The list of 3,000 highlights is read a little at a time: the page on the screen, an undo and whatever the person does next do not wait for all of it."""
    m, e, bad = st["mid"]["annot"], st["end"]["annot"], []
    if m["count"] != 3001 or e["count"] != 3000 or e["dirty"] or [i["page"] for i in e["items"]] != [1 + i // 4 for i in range(300)] or any("line %d of" % (n % 4) not in i["text"] for n, i in enumerate(e["items"])):
        bad.append("the list: %s and %s of 3,001 and 3,000" % (m["count"], e["count"]))
    for job in ("list", "undo"):
        if e["job_max_ms"][job] > e["list_at_open_ms"] / 4:
            bad.append("%s: %.0f ms in one piece, the whole list took %.0f" % (job, e["job_max_ms"][job], e["list_at_open_ms"]))
    return bad


def chk_tiles(d, st):
    """800 %: what is far from the view goes, and a screen down and up again draws nothing twice."""
    m, e = st["mid"], st["end"]
    bad = [] if m["canvas"]["cache"]["mib"] < 200 and m["render"]["renders"] > 60 else ["%s MiB of bitmaps after %s drawings" % (m["canvas"]["cache"]["mib"], m["render"]["renders"])]
    return bad + ([] if e["render"]["renders"] == m["render"]["renders"] and e["canvas"]["missing_visible"] == 0 else ["%s drawings on the way back" % (e["render"]["renders"] - m["render"]["renders"])])


def chk_labels(d, st):
    e = st["end"]["frame"]
    boxes = [i.get("edit_text") for i in e["toolbar"] if i.get("edit_text")]
    return [] if LABEL + "30 (30 / 30" in e["status_right"] and boxes == [LABEL + "30"] else ["the status bar says %r, the page box %r" % (e["status_right"], boxes)]


def chk_toolbar(d, st):
    m, e = st["mid"], st["end"]
    return [] if not m["frame"]["toolbar_shown"] and e["frame"]["toolbar_shown"] else ["the keys go to a search box that is not on the screen"]


def chk_dialog(d, st):
    """The scaling of the screen changes while a dialog is open: what was typed and chosen stays, and nothing is cut off."""
    m, e = st["mid"]["dialogs"], st["end"]["dialogs"]
    if not m["kind"] or e["kind"] != m["kind"]:
        return ["the dialog %r became %r" % (m["kind"], e["kind"])]
    cut = [len(x["lint"]["clipped"]) + len(x["lint"]["overlap"]) for x in (m, e)]
    bad = [] if e["fields"] == m["fields"] else ["the fields became %r" % e["fields"]]
    bad += [] if e["client_w"] == 2 * m["client_w"] and 0 <= e["client_h"] - 2 * m["client_h"] <= 80 else ["%s x %s became %s x %s" % (m["client_w"], m["client_h"], e["client_w"], e["client_h"])]      # a line more is no harm
    return bad + ([] if cut[1] <= cut[0] else ["cut off or covered: %r" % e["lint"]])


LABEL = "Supplementary-Material-"
CASES = {
    "mixed_sizes": (["mixed"], "cmd CmdSidebar\nopen mixed.pdf\nwait-idle 9000\nzoom fit-width\nwait-idle 9000\ngoto 30\nwait-idle 9000\nsleep 200\ncmd CmdReload\nwait-idle 9000\nsleep 300\ndump-state mid\n"
                    "zoom fit-page\nwait-idle 9000\ncmd CmdReload\nwait-idle 9000\nsleep 300\n" + t_hostile.END, chk_mixed),
    "many_comments": (["comments"], "open comments.pdf\nwait-idle 60000\n" + t_hostile.HIGHLIGHT.replace("5000", "60000") + "dump-state mid\ncmd CmdUndo\nwait-idle 60000\n" + t_hostile.END, chk_comments),
    "tiles_far_away": (["hundred"], "open hundred.pdf\nwait-idle 9000\ngoto 10\nzoom 800\nwait-idle 15000\n" + "scrollrun 45 3 5\nwait-idle 15000\n" * 3 + "cmd CmdScreenDown\nwait-idle 9000\ndump-state mid\n"
                       "cmd CmdScreenUp\nwait-idle 9000\n" + t_hostile.END, chk_tiles),
    "long_labels": (["labels"], "open labels.pdf\nwait-idle 9000\ngoto 30\nwait-idle 9000\nsleep 200\n" + t_hostile.END, chk_labels),
    "find_without_toolbar": (["one"], "open one.pdf\nwait-idle 9000\ncmd CmdToolbar\nsleep 100\ndump-state mid\ncmd CmdFind\nsleep 100\n" + t_hostile.END, chk_toolbar),
    "goto_without_toolbar": (["one"], "open one.pdf\nwait-idle 9000\ncmd CmdToolbar\nsleep 100\ndump-state mid\ncmd CmdGoToPage\nsleep 100\n" + t_hostile.END, chk_toolbar),
    "dialog_dpi": (["one"], "open one.pdf\nwait-idle 9000\ncmd CmdWatermark\nsleep 300\nwait-idle 9000\ndlg-set text Draft\ndlg-set angle 2\ndlg-set angle_deg 33\ndlg-set pages_range 1\ndlg-set range_text 1-1\n"
                   "dump-state mid\ndpi 192\nsleep 200\nwait-idle 9000\n" + t_hostile.END, chk_dialog),
    "dialog_dpi_paragraph": (["one"], "open one.pdf\nwait-idle 9000\ncmd CmdPassword\nsleep 300\nwait-idle 9000\ndlg-set user_pw secret\ndump-state mid\ndpi 192\nsleep 200\nwait-idle 9000\n" + t_hostile.END, chk_dialog),
    "large_page": (["plan_page"], "open plan_page.pdf\nwait-idle 8000\nzoom 150\nwait-idle 15000\n" + t_hostile.END, chk_large),
    "thumbs_far_away": (["many"], "open many.pdf\nwait-idle 8000\ncmd CmdSidebar\ndpi 192\nwait-idle 8000\n" + "sidebar-wheel -900\nwait-idle 5000\n" * 60 + t_hostile.END, chk_thumbs),
    "too_many_files": (["one"], "open one.pdf\nwait-idle 8000\norg-open\nwait-idle 8000\norg-drop 2" + " one.pdf" * 17 + "\nsleep 300\nwait-idle 8000\ndump-state mid\n"
                       "org-drop 2" + " one.pdf" * 16 + "\nsleep 300\nwait-idle 8000\nsleep 200\n" + t_hostile.END, chk_files),
}
CLI = {"cli_text_pages": (["hundred"], cli_text_pages), "cli_rotate": (["hundred"], cli_rotate), "cli_every_place": (["words"], cli_every_place), "cli_long_plan": (["one"], cli_long_plan)}

if __name__ == "__main__":
    t_hostile.FILES, t_hostile.WINDOW, t_hostile.CLI = FILES, CASES, CLI
    sys.exit(t_hostile.main())
