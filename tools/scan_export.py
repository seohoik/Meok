#!/usr/bin/env python3
"""scan_export.py: look for words that must not leave the house in a release archive or folder (WP-4.2; used on the source zip, the installer's payload and the portable zip).

    python3 -I tools/scan_export.py --terms <term file> [--allow <allow file>] [--json] <zip-or-folder>...

The term file is NOT in the repository (the person who releases keeps it): one term per line, `#` comments and blank lines ignored. A plain line is a case-insensitive substring,
looked for as UTF-8 and as UTF-16LE (the strings of a Windows program and of an NSIS installer are UTF-16). A line `re:<pattern>` is a regular expression (case-sensitive) read
against the file as text (UTF-8, undecodable bytes replaced). The allow file lists hits that were reviewed and are fine: `<path glob>::<term line>` (the term line exactly as it stands
in the term file; the path is the path inside the archive or folder). An entry that allows nothing is reported, so the list cannot go stale.
Archives inside an archive that are third-party downloads (*.tar.gz, *.tgz) are not opened: their hash is pinned in tools/toolchain.lock. Every other zip inside is.
Exit status 0: no hit that is not allowed. 1: a hit. 2: bad arguments."""
import argparse
import fnmatch
import io
import json
import re
import sys
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True
SKIP_SUFFIXES = (".tar.gz", ".tgz")


def load_terms(path: Path):
    terms = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        t = line.strip()
        if t and not t.startswith("#"):
            terms.append(t)
    return terms


def compile_terms(terms):
    out = []
    for t in terms:
        if t.startswith("re:"):
            out.append((t, "re", re.compile(t[3:])))
        else:
            out.append((t, "plain", [t.lower().encode("utf-8"), t.lower().encode("utf-16-le")]))
    return out


def scan_bytes(name: str, data: bytes, compiled, hits: list, used_skip: list):
    low = data.lower() if any(k == "plain" for _, k, _ in compiled) else b""
    text = None
    for term, kind, pat in compiled:
        if kind == "plain":
            for needle, enc in zip(pat, ("utf-8", "utf-16-le")):
                i = low.find(needle)
                if i >= 0:
                    ctx = data[max(0, i - 24):i + len(needle) + 24]
                    if enc == "utf-16-le" and i % 2:
                        ctx = ctx[1:]
                    hits.append({"path": name, "term": term, "context": ctx.decode(enc, "replace").replace("\n", " ").replace("\r", " ")[:80]})
                    break
        else:
            if text is None:
                text = data.decode("utf-8", "replace")
            m = pat.search(text)
            if m:
                hits.append({"path": name, "term": term, "context": text[max(0, m.start() - 24):m.end() + 24].replace("\n", " ")[:80]})


def scan_zip(zf: zipfile.ZipFile, prefix: str, compiled, hits, skipped):
    for zi in zf.infolist():
        if zi.is_dir():
            continue
        name = prefix + zi.filename
        if name.lower().endswith(SKIP_SUFFIXES):
            skipped.append(name)
            continue
        data = zf.read(zi)
        if name.lower().endswith(".zip"):
            try:
                scan_zip(zipfile.ZipFile(io.BytesIO(data)), name + "!", compiled, hits, skipped)
                continue
            except zipfile.BadZipFile:
                pass
        scan_bytes(name, data, compiled, hits, skipped)
        scan_bytes(name + " (file name)", zi.filename.encode("utf-8"), compiled, hits, skipped)


def scan_target(p: Path, compiled):
    hits, skipped, files = [], [], 0
    if p.is_dir():
        for f in sorted(x for x in p.rglob("*") if x.is_file()):
            rel = str(f.relative_to(p)).replace("\\", "/")
            files += 1
            if rel.lower().endswith(SKIP_SUFFIXES):
                skipped.append(rel)
                continue
            if rel.lower().endswith(".zip"):
                with zipfile.ZipFile(f) as zf:
                    scan_zip(zf, rel + "!", compiled, hits, skipped)
            else:
                scan_bytes(rel, f.read_bytes(), compiled, hits, skipped)
            scan_bytes(rel + " (file name)", rel.encode("utf-8"), compiled, hits, skipped)
    elif zipfile.is_zipfile(p):
        with zipfile.ZipFile(p) as zf:
            files = len(zf.namelist())
            scan_zip(zf, "", compiled, hits, skipped)
    else:
        raise SystemExit(f"scan_export: {p} is neither a folder nor a zip file")
    return hits, skipped, files


def load_allow(path):
    out = []
    if path:
        for line in Path(path).read_text(encoding="utf-8-sig").splitlines():
            if line.strip() and not line.lstrip().startswith("#"):
                g, _, t = line.partition("::")
                out.append((g.strip(), t.strip()))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--terms", required=True, type=Path)
    ap.add_argument("--allow", type=Path)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("targets", nargs="+", type=Path)
    a = ap.parse_args(argv)
    compiled = compile_terms(load_terms(a.terms))
    if not compiled:
        print("scan_export: the term file has no term", file=sys.stderr)
        return 2
    allow = load_allow(a.allow)
    used = set()
    result = []
    bad = 0
    for tgt in a.targets:
        hits, skipped, files = scan_target(tgt, compiled)
        kept = []
        for h in hits:
            ok = False
            for i, (g, t) in enumerate(allow):
                if t == h["term"] and fnmatch.fnmatch(h["path"], g):
                    used.add(i)
                    ok = True
            if not ok:
                kept.append(h)
        bad += len(kept)
        result.append({"target": str(tgt), "files": files, "skipped": skipped, "hits": kept, "allowed": len(hits) - len(kept)})
    stale = [f"{g}::{t}" for i, (g, t) in enumerate(allow) if i not in used]
    if a.json:
        print(json.dumps({"results": result, "stale_allow": stale, "terms": len(compiled)}, indent=1))
    else:
        for r in result:
            print(f"{r['target']}: {r['files']} files, {len(r['hits'])} hits, {r['allowed']} allowed, {len(r['skipped'])} third-party archives not opened")
            for h in r["hits"]:
                print(f"  {h['path']}: {h['term']}: ...{h['context']}...")
        for s in stale:
            print(f"  allow entry that allowed nothing: {s}")
    return 1 if bad or stale else 0


if __name__ == "__main__":
    sys.exit(main())
