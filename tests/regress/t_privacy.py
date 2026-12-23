#!/usr/bin/env python3
"""t_privacy.py: what the program leaves behind on the computer and in the file (1.0.3).

    python3 tests/regress/t_privacy.py --exe build/out/release/Meok.exe [--runner CMD] [--work DIR] [--keep] [--only NAME[,NAME]]

Each case drives the real window with one script (--selftest-ui), then looks at the profile folder and at the file. A file that was opened without history is edited, saved, read again,
opened with its password, rearranged and saved under another name: neither its name nor its text may be in the profile. A file that was saved before it was redacted has a copy in the
backup folder: the result says so, and deletes it only when it is told to. An author that is cleared in the properties is gone from the whole file.
--runner: a command in front of the program (`wine` on Linux). Standard library only. Exit status 0: every case passed."""
import argparse
import concurrent.futures
import hashlib
import json
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

NUMBER = b"900101-1234568"                                                           # made up
AUTHOR = "Alice Example"
KILLED = 137
PAD = bytes.fromhex("28BF4E5E4E758A4164004E56FFFA01082E2E00B6D0683E802F0CA9FE6453697A")

XMP = """<?xpacket begin="" id="W5M0MpCehiHzreSzNTczkc9d"?>
<x:xmpmeta xmlns:x="adobe:ns:meta/"><rdf:RDF xmlns:rdf="http://www.w3.org/1999/02/22-rdf-syntax-ns#">
<rdf:Description rdf:about="" xmlns:pdfaid="http://www.aiim.org/pdfa/ns/id/"><pdfaid:part>2</pdfaid:part><pdfaid:conformance>B</pdfaid:conformance></rdf:Description>
<rdf:Description rdf:about="" xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:creator><rdf:Seq><rdf:li>%s</rdf:li></rdf:Seq></dc:creator>
<dc:title><rdf:Alt><rdf:li xml:lang="x-default">Kept title</rdf:li></rdf:Alt></dc:title></rdf:Description>
</rdf:RDF></x:xmpmeta>
<?xpacket end="w"?>""" % AUTHOR


def rc4(key, data):
    s, j, out = list(range(256)), 0, bytearray()
    for i in range(256):
        j = (j + s[i] + key[i % len(key)]) & 255
        s[i], s[j] = s[j], s[i]
    i = j = 0
    for c in data:
        i = (i + 1) & 255
        j = (j + s[i]) & 255
        s[i], s[j] = s[j], s[i]
        out.append(c ^ s[(s[i] + s[j]) & 255])
    return bytes(out)


def make_pdf(path: Path, password=None, info=None, xmp=None, pages=3):
    """password: encrypted with it (RC4, 40 bits: enough to be asked for it)."""
    first = 4
    objs = [b"<< /Type /Catalog /Pages 2 0 R%s >>" % (b" /Metadata %d 0 R" % (first + 2 * pages) if xmp else b""),
            b"<< /Type /Pages /Count %d /Kids [%s] >>" % (pages, b" ".join(b"%d 0 R" % (first + 2 * i) for i in range(pages))),
            b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    fid, perm = hashlib.md5(path.name.encode()).digest(), (0xFFFFFFFC).to_bytes(4, "little")
    if password:
        pw = (password.encode() + PAD)[:32]
        o = rc4(hashlib.md5(pw).digest()[:5], pw)
        key = hashlib.md5(pw + o + perm + fid).digest()[:5]

    def stream(num, body, extra=b""):
        if password:
            body = rc4(hashlib.md5(key + num.to_bytes(3, "little") + b"\0\0").digest()[:10], body)
        return b"<<%s /Length %d >>\nstream\n%s\nendstream" % (extra, len(body), body)

    for i in range(pages):
        text = b"Resident %s end" % NUMBER if i == 0 else b"Page %d" % (i + 1)
        objs.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 400 300] /Resources << /Font << /F1 3 0 R >> >> /Contents %d 0 R >>" % (first + 2 * i + 1))
        objs.append(stream(len(objs) + 1, b"BT /F1 12 Tf 40 240 Td (%s) Tj ET" % text))
    if xmp:
        objs.append(stream(len(objs) + 1, xmp.encode("utf-8"), b" /Type /Metadata /Subtype /XML"))
    trailer = b"/Root 1 0 R /ID [<%s> <%s>]" % (fid.hex().encode(), fid.hex().encode())
    if info:
        objs.append(info.encode("latin-1"))
        trailer += b" /Info %d 0 R" % len(objs)
    if password:
        objs.append(b"<< /Filter /Standard /V 1 /R 2 /P -4 /O <%s> /U <%s> >>" % (o.hex().encode(), rc4(key, PAD).hex().encode()))
        trailer += b" /Encrypt %d 0 R" % len(objs)
    out, off = b"%PDF-1.7\n", []
    for n, body in enumerate(objs, 1):
        off.append(len(out))
        out += b"%d 0 obj\n%s\nendobj\n" % (n, body)
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1) + b"".join(b"%010d 00000 n \n" % x for x in off)
    out += b"trailer\n<< /Size %d %s >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, trailer, xref)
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


NOTICED = "settings-set SaveNoticeShown 1\n"
PRIVATE = "open-private secret.pdf\nwait-idle 20000\nsleep 300\n"
OPEN = NOTICED + "open secret.pdf\nwait-idle 20000\nsleep 300\n"
EDIT = "drag-pt 1 30 45 260 70\nsleep 300\ncmd CmdHighlight\nsleep 400\nwait-idle 5000\n"
SAVE = "cmd CmdSave\nsleep 700\nwait-idle 10000\n"
TICK = "rec-tick\nsleep 900\nwait-idle 5000\n"                                       # what the timer does once a minute: the recovery copy
WORK = EDIT + TICK + SAVE + EDIT + TICK + "dump-state end\nrec-kill %d\n" % KILLED  # saved once, then ended with a change that is not saved
SETTLE = "sleep 900\nwait-idle 20000\nsleep 300\n"
REDACT = """cmd CmdPiiScan
sleep 200
wait-idle 10000
sleep 300
cmd CmdRedactApply
sleep 300
%s
red-confirm ok
sleep 1200
wait-idle 20000
sleep 700
"""
TO_COPY, OVER = REDACT % "red-confirm-set target out.pdf", REDACT % "red-confirm-set overwrite 1"
PROPS = "cmd CmdDocInfo\nsleep 300\nwait-idle 5000\ndump-state mid\ndlg-set author \"\"\ndlg-click ok\nsleep 300\nwait-idle 5000\n"
END = "dump-state end\nquit\n"


def traces(d: Path):
    """Every file of the profile that names the document or holds its text."""
    bad = []
    for p in sorted(x for x in (d / "prof").rglob("*") if x.is_file()):
        c = content(p)
        if "secret" in p.name.lower() or b"secret" in c.lower() or "secret".encode("utf-16-le") in c.lower() or NUMBER in c:
            bad.append(str(p.relative_to(d / "prof")))
    return bad


def private(saved):
    def check(d, states):
        bad = ["left behind in the profile: " + ", ".join(traces(d))] if traces(d) else []
        if not states["end"]["frame"].get("private_doc"):
            bad.append("the window has forgotten that the file is private")
        if (d / saved).read_bytes() == (d / "secret.before").read_bytes():
            bad.append("%s was not saved" % saved)
        return bad
    return check


def first_save(d, states):
    said = json.dumps(states["mid"], ensure_ascii=False)
    return private("secret.pdf")(d, states) + ([] if "백업하지 않습니다" in said or "no backup" in said else ["the notice before the first save promises a backup"])


def recorded(d, states):
    """The other cases look for nothing: this one shows that there is something to be found when a file is opened as usual."""
    t = traces(d)
    return [] if any("backup" in x for x in t) and any("recovery" in x for x in t) and any("history" in x for x in t) else ["found only: " + ", ".join(t)]


def names(d):
    return sorted(p.name.split("_", 1)[1] for p in (d / "prof" / "backup").iterdir())


ALL = ["SECRET.pdf", "other.pdf", "secret.pdf", "secret.pdf", "their secret.pdf"]


def told(target, left=ALL, count=3, removed=0, button=True):
    def check(d, states):
        v = states["end"]["redact"]["dialog"]
        have = (v.get("old_backups"), v.get("backups_button"), v.get("backups_removed"))
        bad = [] if have == (count, button, removed) else ["the result speaks of %r old backup(s), button %r, %r deleted" % have]
        if names(d) != left:
            bad.append("the backup folder holds %r" % names(d))
        return bad + (["the redacted file still holds the number"] if NUMBER in content(d / target) or not (d / target).exists() else [])
    return check


def in_use(d, states):
    """Another program holds one of the copies: the window says that it is still there, and the button works again."""
    v = states["mid"]["redact"]["dialog"]
    have = (v.get("old_backups"), v.get("backups_button"), v.get("backups_removed"))
    return ([] if have == (1, True, 2) else ["with a copy in use the result speaks of %r old backup(s), button %r, %r deleted" % have]) + told("out.pdf", ["other.pdf", "their secret.pdf"], 0, 3, False)(d, states)


def author_gone(d, states):
    c = content(d / "secret.pdf")
    bad = [] if states["mid"]["dialogs"]["fields"]["author"] == AUTHOR else ["the properties do not show the author"]
    if AUTHOR.encode() in c or AUTHOR.encode("utf-16-be") in c:
        bad.append("the author is still in the file")
    if b"Kept title" not in c or b"<pdfaid:part>2<" not in c:
        bad.append("more than the author is gone")
    return bad


FILES = {"password": {"password": "key"}, "author": {"info": "<< /Author (%s) /Title (Kept title) >>" % AUTHOR, "xmp": XMP}, "author_xmp_only": {"info": "<< /Title (Kept title) >>", "xmp": XMP}}
# name: (script, check)
CASES = {
    "normal_work": (OPEN + WORK, recorded),
    "private_work": (NOTICED + PRIVATE + WORK, private("secret.pdf")),
    "private_first_save": (PRIVATE + EDIT + "cmd CmdSave\nsleep 400\ndump-state mid\ndlg-click ok\nsleep 700\nwait-idle 10000\n" + "dump-state end\nrec-kill %d\n" % KILLED, first_save),
    "private_reload": (NOTICED + PRIVATE + "cmd CmdReload\n" + SETTLE + WORK, private("secret.pdf")),
    "private_password": (NOTICED + PRIVATE + "dlg-type password key\ndlg-click ok\n" + SETTLE + WORK, private("secret.pdf")),
    "private_organiser": (NOTICED + PRIVATE + "org-open\nwait-idle 5000\norg-click 2\norg-cmd rotate-right\norg-save\n" + SETTLE + "org-close\n" + WORK, private("secret.pdf")),
    "private_organiser_copy": (NOTICED + PRIVATE + "org-open\nwait-idle 5000\norg-click 2\norg-cmd rotate-right\norg-save-as secret-2.pdf\n" + SETTLE + "org-close\n" + WORK, private("secret-2.pdf")),
    "private_save_as": (NOTICED + PRIVATE + EDIT + "save-as secret-2.pdf\n" + SETTLE + WORK, private("secret-2.pdf")),
    "old_backups_told": (OPEN + EDIT + SAVE + TO_COPY + END, told("out.pdf")),
    "old_backups_told_over": (OPEN + EDIT + SAVE + OVER + END, told("secret.pdf")),
    "old_backups_closed": (OPEN + EDIT + SAVE + TO_COPY + "vd-click close\nsleep 500\n" + END, told("out.pdf", button=False)),
    "old_backups_deleted": (OPEN + EDIT + SAVE + TO_COPY + "vd-click backups\nsleep 500\nwait-idle 5000\nsleep 200\n" + END, told("out.pdf", ["other.pdf", "their secret.pdf"], 0, 3, False)),
    "old_backups_in_use": (OPEN + EDIT + SAVE + TO_COPY + "lock-file prof/backup/PLANTED-2_secret.pdf\nvd-click backups\nsleep 500\nwait-idle 5000\nsleep 200\ndump-state mid\nunlock-file\n"
                           "vd-click backups\nsleep 500\nwait-idle 5000\nsleep 200\n" + END, in_use),
    "old_backups_none": (OPEN + TO_COPY + END, told("out.pdf", ["other.pdf"], 0, 0, False)),
    "author": (OPEN + PROPS + SAVE + END, author_gone),
    "author_xmp_only": (OPEN + PROPS + SAVE + END, author_gone),
}


def run_case(name, exe, runner, work: Path):
    script, check = CASES[name]
    d = work / name
    d.mkdir(parents=True)
    make_pdf(d / "secret.pdf", **FILES.get(name.replace("private_", ""), {}))
    shutil.copyfile(d / "secret.pdf", d / "secret.before")
    if name.startswith("old_backups"):                                               # copies of other saves, as the program names them; the last save of "secret.pdf" is made by the script
        b, now = d / "prof" / "backup", time.strftime("%Y%m%d-%H%M%S", time.localtime(time.time() - 7200))
        b.mkdir(parents=True)
        for n in ["_other.pdf"] if name.endswith("none") else ["_other.pdf", "_SECRET.pdf", "-2_secret.pdf", "_their secret.pdf"]:
            shutil.copyfile(d / "secret.pdf", b / (now + n))
        script = script.replace("PLANTED", now)
    (d / "script.txt").write_text(script, encoding="utf-8")
    cmd = runner + [str(exe), "--selftest-ui", "script.txt", "--out", "out", "--base", ".", "--test-profile-dir", "prof"]
    try:
        r = subprocess.run(cmd, cwd=d, stdin=subprocess.DEVNULL, capture_output=True, timeout=120)
    except subprocess.TimeoutExpired:
        return name, ["the program did not end within 120 s"]
    res = d / "out" / "result.json"
    if r.returncode != (KILLED if "rec-kill" in script else 0):
        return name, ["exit status %d: %s" % (r.returncode, (res.read_text("utf-8") if res.exists() else r.stderr.decode("utf-8", "replace"))[:400])]
    states = {p.stem: json.loads(p.read_text("utf-8")) for p in (d / "out").glob("*.json") if p.stem in ("mid", "end")}
    if "end" not in states:
        return name, ["no state file"]
    return name, check(d, states)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work")
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only")
    a = ap.parse_args()
    work = Path(a.work) if a.work else Path(tempfile.mkdtemp(prefix="meok-privacy-"))
    failed = 0
    try:
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
            for name, bad in ex.map(lambda n: run_case(n, Path(a.exe).resolve(), shlex.split(a.runner), work), a.only.split(",") if a.only else list(CASES)):
                failed += bool(bad)
                print("%-28s %s" % (name, "ok" if not bad else "FAILED: " + "; ".join(bad)), flush=True)
    finally:
        if not a.keep and not a.work:
            shutil.rmtree(work, ignore_errors=True)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
