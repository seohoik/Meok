#!/usr/bin/env python3
"""Runs the unit suites that are built into meokdev.dll and lists every test that failed.

    python3 tests/units.py --exe build/out/release/meok-devhost.exe [--runner CMD] [--jobs N] [--only SUITE[,SUITE]] [--without SUITE[,SUITE]]

Each suite runs in its own process and its own temporary folder, so a crash in one does not hide the others. --runner: a command in front of the program (`wine` on Linux).
Standard library only. Exit status 0: every test of every suite passed."""
import argparse
import json
import os
import shlex
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def call(cmd, args, timeout):
    """One run in a fresh folder: (exit code, the JSON document or None, the end of what it wrote to stderr)."""
    with tempfile.TemporaryDirectory(prefix="meok-units-", ignore_cleanup_errors=True) as d:
        try:
            r = subprocess.run(cmd + args, cwd=d, env={**os.environ, "TEMP": d, "TMP": d}, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return None, None, "no answer after %d s" % timeout
    try:
        doc = json.loads(r.stdout.decode("utf-8", "replace"))
    except ValueError:
        doc = None
    return r.returncode, doc, r.stderr.decode("utf-8", "replace").strip()[-300:]


def run_suite(cmd, suite, names, timeout):
    """(seconds, number of tests that passed, [what failed])"""
    t0 = time.monotonic()
    code, doc, err = call(cmd, ["selftest", "--run", suite], timeout)
    if not doc or "tests" not in doc:
        return time.monotonic() - t0, 0, ["%s: the suite gave no result (exit code %s) %s" % (suite, code, err)]
    tests = {t["name"]: t for t in doc["tests"]}
    bad = ["%s: %s" % (n, t.get("message", "")) for n, t in tests.items() if not t["ok"]]
    bad += ["%s: listed, but it did not run" % n for n in names if n not in tests]
    if not bad and code != 0:
        bad.append("%s: every test passed, but the exit code is %s" % (suite, code))
    return time.monotonic() - t0, sum(1 for t in tests.values() if t["ok"]), bad


def main():
    ap = argparse.ArgumentParser(description="Meok's unit suites")
    ap.add_argument("--exe", required=True)
    ap.add_argument("--runner", default="")
    ap.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    ap.add_argument("--only", default="")
    ap.add_argument("--without", default="", help="suites that another run covers")
    ap.add_argument("--timeout", type=int, default=300, help="seconds for one suite")
    a = ap.parse_args()
    cmd = shlex.split(a.runner) + [str(Path(a.exe).resolve())]

    code, doc, err = call(cmd, ["selftest", "--list"], a.timeout)
    if not doc or not doc.get("tests"):
        print("the list of tests could not be read (exit code %s) %s" % (code, err))
        return 1
    suites = {}
    for n in doc["tests"]:
        suites.setdefault(n.split(".")[0], []).append(n)
    only, without = [s for s in a.only.split(",") if s], [s for s in a.without.split(",") if s]
    unknown = [s for s in only + without if s not in suites]
    if unknown:
        print("no such suite: " + ", ".join(unknown))
        return 1
    suites = {s: v for s, v in suites.items() if (not only or s in only) and s not in without}
    if not suites:
        print("no suite is left to run")
        return 1
    if without:
        print("not run here: " + ", ".join(without))

    passed, failed = 0, []
    with ThreadPoolExecutor(max(1, a.jobs)) as ex:
        for suite, (secs, n, bad) in zip(suites, ex.map(lambda s: run_suite(cmd, s, suites[s], a.timeout), suites)):
            print("%-10s %3d of %3d  %5.1f s  %s" % (suite, n, len(suites[suite]), secs, "ok" if not bad else "FAILED"), flush=True)
            passed += n
            failed += bad
    print("%d of %d tests passed" % (passed, sum(len(v) for v in suites.values())))
    for b in failed:
        print("FAILED " + b)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
