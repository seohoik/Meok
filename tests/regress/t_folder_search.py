#!/usr/bin/env python3
"""t_folder_search.py: the window "폴더에서 찾기" (1.2), driven with scripts. Python 3.9 or later, standard library.

    python3 tests/regress/t_folder_search.py --exe dist/Meok.exe [--runner wine] [--only name,name] [--work DIR] [--keep]

What the index holds is checked by t_index.py. These cases look at what a person sees and does: words typed into the box, a hit that is opened, files that change while the window is open, files that could
not be searched, folders that are added and taken out, an index that is damaged or erased, a document that is saved while there is an index, and the window as a program of its own."""
import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from t_index import korean                                                          # noqa: E402
from t_scans import SCANS, make_pdf as scans                                        # noqa: E402

BEGIN = "fs-open\nfs-add docs\nfs-wait-files %d\n"
FIND = "clear\ntype %s\nfs-wait\n"


class Case:
    def __init__(self, a, name):
        self.a, self.bad, self.n = a, [], 0
        self.d = a.work / name
        self.docs = self.d / "docs"
        self.docs.mkdir(parents=True)
        for p in (self.d, self.docs):
            p.chmod(0o777)

    def want(self, ok, text):
        if not ok:
            self.bad.append(text)
        return ok

    def start(self, *args, env=None):
        return subprocess.Popen(self.a.run + [str(self.a.exe), *args], cwd=self.d, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env={**os.environ, **(env or {})})

    def begin(self, script, env=None, more=()):
        """The program with a script; its state files come from end()."""
        self.n += 1
        out, name = "out%d" % self.n, "script%d.txt" % self.n
        (self.d / name).write_text(script + "dump-state end\n", encoding="utf-8")
        return self.start("--selftest-ui", name, "--out", out, "--base", ".", "--test-profile-dir", "prof", *more, env=env), self.d / out

    def end(self, run):
        p, out = run
        try:
            p.communicate(timeout=110)
        except subprocess.TimeoutExpired:
            p.kill()
            self.want(False, "the program did not end")
            return {}
        res = json.loads((out / "result.json").read_text("utf-8")) if (out / "result.json").exists() else {}
        self.want(res.get("ok"), "script: %s, exit status %s" % (res.get("failures", "no result"), p.returncode))
        return {f.stem: json.loads(f.read_text("utf-8")) for f in out.glob("*.json") if f.stem not in ("result", "final-state")}

    def run(self, script, **kw):
        return self.end(self.begin(script, **kw))

    def cli(self, *args):
        r = self.start("--cli", *args)
        out = r.communicate(timeout=110)[0].decode("utf-8", "replace")
        try:
            return json.loads(out)
        except ValueError:
            return {"raw": out[-300:]}

    def wait(self, what, pred, seconds=40):
        t = time.time()
        while time.time() - t < seconds:
            if pred():
                return True
            time.sleep(0.25)
        return self.want(False, "timed out: " + what)

    def ready(self, run, name="ready"):
        return self.wait("the script's signal", lambda: (run[1] / name).exists() or run[0].poll() is not None)


def hits(state):
    return [h["file"] for h in state["folder_search"].get("hits", [])]


def folder(c):
    korean(c.docs / "a.pdf", ["첫 문서 사과"], ["둘째 쪽 배와 사과 상자", "사과"])
    korean(c.docs / "b.pdf", ["사과는 여기에도", "상자는 다른 곳에"])
    korean(c.docs / "c.pdf", ["감만 있다"])
    old = time.time() - 86400 * 30
    os.utime(c.docs / "a.pdf", (old, old))


# ---------------------------------------------------------------------------------------------------------------- the cases

def finds_and_opens(c):
    """Words are looked for while they are typed; Enter opens the hit on its page; words that stand together are shown together."""
    folder(c)
    s = c.run(BEGIN % 3 + FIND % "사과" + "dump-state one\nkey ENTER\nkey DOWN\nkey ENTER\ndump-state opened\nfs-press 정렬\ndump-state many\n" + "fs-focus edit\n" + FIND % '"“사과 상자”"' + "dump-state two\nkey ENTER\n")
    if c.bad:
        return
    one, many = s["one"]["folder_search"], s["many"]["folder_search"]
    c.want((one["documents"], one["places"], hits(s["one"])) == (2, 4, ["b.pdf", "a.pdf"]), "the later file is not first: %s" % one)
    c.want(hits(s["many"]) == ["a.pdf", "b.pdf"], "the order by places: %s" % hits(s["many"]))
    c.want(many["hits"][many["selected"]]["file"] == "a.pdf", "the selected row does not stay selected: %s" % many)
    c.want((s["opened"]["folder_search"]["opened"], s["opened"]["folder_search"]["last_open"]) == (2, "1 a.pdf"), "opened: %s" % s["opened"]["folder_search"]["last_open"])
    two = s["two"]["folder_search"]["hits"]
    c.want([(h["file"], h["page"], h["found"]) for h in two] == [("a.pdf", 2, "사과 상자")], "the two words together: %s" % two)
    c.want(s["end"]["folder_search"]["last_open"] == "2 a.pdf", "opened on: %s" % s["end"]["folder_search"]["last_open"])
    c.want("사과" not in json.dumps(s["end"].get("home", {}), ensure_ascii=False), "the words are on a command line: %s" % s["end"].get("home"))


def opened_document(c):
    """The document that a hit opens is searched for the same words; and it says so when they are not in its text."""
    folder(c)
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsleep 300\nwait-idle 20000\n", env={"MEOK_FIND": "사과"})
    f = s.get("end", {}).get("find", {})
    c.want((f.get("needle"), f.get("hits")) == ("사과", 3), "it is not searched: %s" % f)
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsleep 300\nwait-idle 20000\nassert-notice 스캔한\n", env={"MEOK_FIND": "없는말"})
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsleep 300\nwait-idle 20000\n", env={"MEOK_FIND": "사" * 400})      # nothing that Meok wrote
    c.want(not s.get("end", {}).get("find", {}).get("needle"), "it looked for something: %s" % s.get("end", {}).get("find"))


def open_already(c):
    """The document is open in a window: that window goes to the page and looks for the words."""
    folder(c)
    run = c.begin("open docs/a.pdf\nwait-idle 20000\ntouch-file @out/ready\nwait-forward 1 40000\nsleep 500\nwait-idle 20000\n")
    if not c.ready(run):
        return
    second = c.start("--background", "--test-profile-dir", "prof", "--page", "2", "docs/a.pdf", env={"MEOK_FIND": "상자"})
    try:
        c.want(second.wait(40) == 0, "the second program: %s" % second.returncode)
    except subprocess.TimeoutExpired:
        second.kill()
        c.want(False, "the second program stays")
    s = c.end(run)
    f = s.get("end", {}).get("find", {})
    c.want((f.get("needle"), f.get("hits"), f.get("current_page")) == ("상자", 1, 2), "it is not searched: %s" % f)


def changes_are_followed(c):
    """A file that is added, changed, renamed or deleted while the window is open; and the words that are shown are looked for again."""
    folder(c)
    run = c.begin(BEGIN % 3 + FIND % "사과" + "fs-assert documents 2\ntouch-file @out/ready\nfs-wait-docs 3 40000\ntouch-file @out/two\nfs-wait-docs 1 40000\ndump-state after\n")
    if not c.ready(run):
        return
    (c.docs / "new").mkdir()
    korean(c.docs / "new" / "d.pdf", ["새 문서의 사과"])
    if c.ready(run, "two"):
        (c.docs / "a.pdf").unlink()
        korean(c.docs / "b.pdf", ["이제는 귤이다"])
        (c.docs / "new" / "d.pdf").rename(c.docs / "new" / "e.pdf")
    s = c.end(run)
    if "after" in s:
        c.want(hits(s["after"]) == ["e.pdf"] and s["after"]["folder_search"]["files"] == 3, "afterwards: %s" % s["after"]["folder_search"])


def not_searched(c):
    """What could not be searched is said beside the result, is listed with the reason, and scans are read at a press."""
    folder(c)
    scans(c.docs / "scan.pdf", ["=A typed page", "letter"])
    (c.docs / "broken.pdf").write_bytes(b"%PDF-1.7\n1 0 obj << /Type /Catalog >> garbage")
    word = SCANS["letter"]["items"][0]
    text = word["text"] if isinstance(word, dict) else word[1] if isinstance(word, (list, tuple)) else word
    s = c.run(BEGIN % 5 + FIND % "없는말" + "dump-state none\nfs-press 보기\nfs-assert view not-searched\ndump-state list\nfs-press 스캔도\nfs-wait 100000\nfs-focus edit\n" + FIND % ('"“%s”"' % text) + "dump-state read\n")
    if c.bad:
        return
    a, b = s["none"]["folder_search"], s["read"]["folder_search"]
    c.want(a["documents"] == 0 and "스캔 1개" in a["note"] and "읽지 못한 문서 1개" in a["note"] and a["not_searched"] == 2, "%s" % a)
    c.want("스캔" not in b["note"] and b["folders"][0]["ocr"] and hits(s["read"]) == ["scan.pdf"], "after reading the scan: %s" % b)


def folders_come_and_go(c):
    """A folder inside one that is there is not added twice; the files of a folder that is taken out are forgotten; erasing takes two presses."""
    folder(c)
    (c.docs / "in").mkdir()
    (c.d / "more").mkdir()
    (c.d / "more").chmod(0o777)
    korean(c.docs / "in" / "x.pdf", ["안쪽 사과"])
    korean(c.d / "more" / "y.pdf", ["다른 폴더 사과"])
    s = c.run(BEGIN % 4 + "fs-add docs/in\nfs-wait\ndump-state inside\nfs-add more\nfs-wait-files 5\n" + FIND % "사과" + "fs-assert documents 4\nfs-press 폴더\nfs-click 0 remove\nfs-wait\ndump-state less\nfs-focus edit\n"
              + FIND % "사과" + "dump-state found\nfs-press 폴더\nfs-press 색인\ndump-state armed\nfs-press 한\nfs-wait\n")
    if c.bad:
        return
    c.want(len(s["inside"]["folder_search"]["folders"]) == 1 and "안에 있어" in s["inside"]["folder_search"]["status"], "a folder inside another: %s" % s["inside"]["folder_search"])
    c.want(s["less"]["folder_search"]["files"] == 1 and hits(s["found"]) == ["y.pdf"], "a folder was taken out: %s" % s["found"]["folder_search"])
    c.want(s["armed"]["folder_search"]["files"] == 1 and s["end"]["folder_search"]["files"] == 0 and not s["end"]["folder_search"]["folders"], "erased: %s" % s["end"]["folder_search"])
    c.want(not list((c.d / "prof" / "index").glob("*")), "files are left: %s" % list((c.d / "prof" / "index").glob("*")))


def stopped_and_continued(c):
    """An update that is stopped keeps what was read; the next one goes on. The window closes while files are read."""
    for i in range(400):
        korean(c.docs / ("%03d.pdf" % i), ["문서 번호 %d" % i] + ["줄 %d %d" % (i, k) for k in range(20)])
    s = c.run("fs-open\nfs-add docs\nsleep 100\nfs-press 멈추기\nfs-wait\ndump-state stopped\nfs-press 다시\nsleep 300\nfs-close\n")
    n = s.get("stopped", {}).get("folder_search", {}).get("files", -1)
    c.want(0 <= n <= 400, "%s files" % n)
    s = c.run("fs-open\nfs-wait-files 400\n" + FIND % '"“번호 377”"')
    if not c.bad:
        c.want(hits(s["end"]) == ["377.pdf"] and s["end"]["folder_search"]["note"] == "", "%s" % s["end"]["folder_search"])


def keyboard(c):
    """Everything can be reached without a mouse, and what is typed anywhere goes into the box."""
    folder(c)
    s = c.run(BEGIN % 3 + FIND % "사과" + "key TAB\nkey DOWN\ndump-state list\ntype 상\nfs-wait\ndump-state typed\nkey ESC\ndump-state cleared\nkey TAB\nkey SPACE\ndump-state pressed\nkey CTRL+3\ndump-state folders\n")
    if c.bad:
        return
    g = {k: v["folder_search"] for k, v in s.items()}
    c.want(g["list"]["selected"] == 1, "down: %s" % g["list"]["selected"])
    c.want(g["typed"].get("query") == "사과상", "typed in the list: %s" % g["typed"].get("query"))
    c.want("query" not in g["cleared"], "Escape does not clear: %s" % g["cleared"].get("query"))
    c.want(g["folders"]["view"] == "folders", "Ctrl+3: %s" % g["folders"]["view"])


def damaged_index(c):
    """An index that cannot be read says so and can be erased, and one that belongs to nobody any more does not stop the program."""
    folder(c)
    c.run(BEGIN % 3)
    for f in (c.d / "prof" / "index").iterdir():
        f.write_bytes(b"\0" * 5000)
    s = c.run("fs-open\nfs-wait\ndump-state broken\nfs-press 색인\nfs-press 한\nfs-wait\ndump-state erased\nfs-add docs\nfs-wait-files 3\n")
    if c.bad:
        return
    c.want(s["broken"]["folder_search"]["error"] == "INDEX_DAMAGED" and s["erased"]["folder_search"]["error"] == "", "%s" % s["broken"]["folder_search"])


def after_a_save(c):
    """A file that Meok saves is read again although no search window is open: what was just taken out must not be found any more."""
    folder(c)
    c.run(BEGIN % 3 + "fs-close\n")
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsave-as docs/copy.pdf\nsleep 2500\nwait-idle 20000\n")
    c.want(s.get("end", {}).get("folder_search", {}).get("updates_after_saves") == 1, "started: %s" % s.get("end", {}).get("folder_search"))
    c.wait("copy.pdf in the index", lambda: any(h["file"].endswith("copy.pdf") for h in c.cli("index", "search", "사과", "--dir", "prof/index").get("hits", [])))
    os.remove(c.docs / "copy.pdf")
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsave-as docs/copy2.pdf\nsleep 300\n")                    # the program ends at once: the re-reading must not be lost
    c.wait("copy2.pdf in the index", lambda: any(h["file"].endswith("copy2.pdf") for h in c.cli("index", "search", "사과", "--dir", "prof/index").get("hits", [])))


def no_index_no_work(c):
    """Whoever does not use the search has no index, and nothing is started after a save."""
    folder(c)
    s = c.run("open docs/a.pdf\nwait-idle 20000\nsave-as docs/copy.pdf\nsleep 2500\nwait-idle 20000\n")
    c.want(s.get("end", {}).get("folder_search", {}).get("updates_after_saves") == 0 and not (c.d / "prof" / "index").exists(), "%s" % s.get("end", {}).get("folder_search"))


def a_program_of_its_own(c):
    """Meok --folder-search: it brings the index up to date by itself, a second start ends at once, and one that is killed leaves an index that can be used."""
    folder(c)
    c.want(c.cli("index", "add", "docs", "--dir", "prof/index").get("ok"), "index add")
    p = c.start("--folder-search", "--background", "--test-profile-dir", "prof")
    try:
        c.wait("three files in the index", lambda: c.cli("index", "status", "--dir", "prof/index").get("files") == 3)
        q = c.start("--folder-search", "--background", "--test-profile-dir", "prof", env={"MEOK_FIND": "사과"})
        try:
            c.want(q.wait(30) == 0, "the second start: %s" % q.returncode)
        except subprocess.TimeoutExpired:
            q.kill()
            c.want(False, "the second start stays")
        c.want(p.poll() is None, "the first one has ended: %s" % p.returncode)
    finally:
        p.kill()
        p.communicate()
    s = c.run("fs-open\nfs-wait\n" + FIND % "사과")
    if not c.bad:
        c.want(hits(s["end"]) == ["b.pdf", "a.pdf"], "%s" % s["end"]["folder_search"])


CASES = [finds_and_opens, opened_document, open_already, changes_are_followed, not_searched, folders_come_and_go, stopped_and_continued, keyboard, damaged_index, after_a_save, no_index_no_work, a_program_of_its_own]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True, type=Path)
    ap.add_argument("--runner", default="")
    ap.add_argument("--work", type=Path)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    a.exe, a.run = a.exe.resolve(), shlex.split(a.runner)
    work = a.work or Path(tempfile.mkdtemp(prefix="meok-search-"))
    a.work = Path(tempfile.mkdtemp(prefix="fs-", dir=work))
    a.work.chmod(0o777)
    only = [n for n in a.only.split(",") if n]
    todo = [f for f in CASES if not only or f.__name__ in only]

    def one(f):
        c = Case(a, f.__name__)
        t = time.time()
        try:
            f(c)
        except Exception as e:                                                      # noqa: BLE001: a case that breaks down is a case that failed
            c.bad.append("%s: %s" % (type(e).__name__, e))
        return f.__name__, c.bad, time.time() - t

    failed = 0
    try:
        with ThreadPoolExecutor(max_workers=3) as ex:
            for name, bad, t in ex.map(one, todo):
                failed += bool(bad)
                print("%-24s %s" % (name, "ok (%.1f s)" % t if not bad else "FAILED: " + "; ".join(bad[:8])), flush=True)
    finally:
        if not a.keep:
            shutil.rmtree(a.work, ignore_errors=True)
    return 1 if failed or not todo else 0


if __name__ == "__main__":
    sys.exit(main())
