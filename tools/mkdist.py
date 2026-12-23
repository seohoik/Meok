#!/usr/bin/env python3
"""mkdist.py: assemble one dist/ from a finished build (design 10, 7.6, 11.2; WP-4.1 and WP-4.2).

    python3 -I tools/mkdist.py --build-out build/out/release --mupdf-src ~/.cache/meok/src/mupdf-1.28.7 --mupdf-tarball ~/.cache/meok/dl/mupdf-1.28.7-source.tar.gz --out <dist dir>

Writes, into --out:
    Meok-Setup-<ver>.exe       the NSIS installer (installer/meok.nsi, built with the toolchain's makensis.exe)
    Meok-portable-<ver>.zip    Meok.exe, meok-cli.exe (the forwarder), meok.portable, LICENSES\\, README-ko.txt, shortcuts-ko.html
    Meok-source-<ver>.zip      the Corresponding Source (tools/source-manifest.txt; the MuPDF tarball verbatim; BUILDING.md)
    LICENSES/                  the licence bundle (installer/licenses.json)
    SHA256SUMS                 every file of the above, written last
and a work folder `<out>/../<out name>.work/` with the staged files (kept: the tests read the stage and the installer's log).

WP-4.9 (R5, R8; C148): the licence bundle is checked against what is LINKED. tools/linkmap.py gives every linked object with its source file; each source path must match a component of
installer/licenses.json (`sources`), and every notice of another author that sits inside a linked MuPDF source file (or a header it includes) must be named by a component (`notices`),
else mkdist stops and names the object. The source zip carries LICENSES/ (with MuPDF-modifications.txt and NOTICE.txt), and the texts of the notices come from the MuPDF tree.

Every byte is a function of the inputs: files are copied with their time set to the date of VERSION, zip entries are sorted and carry that date, a zip is made with a fixed
compression level, and the installer is built from a stage folder whose files have that time. Two runs on the same inputs give the same bytes (tests/suites/t_pkg.py).
The tarball of MuPDF is checked against tools/toolchain.lock first. Nothing here reads the network or the registry, and nothing here runs the installer.
Python standard library only; no sudo."""
import argparse
import fnmatch
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent
HOME = Path.home()
TC = Path(os.environ.get("MEOK_TOOLCHAIN", HOME / ".local" / "share" / "meok-toolchain"))
README_PLACEHOLDER = "Meok 사용 안내(README-ko)는 이 빌드에 아직 들어 있지 않습니다.\r\n"
COPYRIGHT_MEOK = "Copyright (C) 2026 the Meok author"                                           # WP-4.9 (R8, C148): the same line is in the About box and the version resource
COPYRIGHT_MUPDF = "MuPDF is Copyright (C) 2006-2026 Artifex Software, Inc."                     # from README of the MuPDF tree ("MuPDF is Copyright (c) 2006-2026 Artifex Software, Inc.")
IJG_SENTENCE = "This software is based in part on the work of the Independent JPEG Group."      # libjpeg's README asks for it when only executable code is distributed
CARD_NAME = "shortcuts-ko.html"                              # the one-page shortcut card (tools/gen_shortcuts.py), shipped beside README-ko.txt (decision 0025)


def die(msg):
    sys.stderr.write(f"mkdist: ERROR: {msg}\n")
    sys.exit(1)


def sha256(p: Path) -> str:
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for b in iter(lambda: f.read(1 << 20), b""):
            h.update(b)
    return h.hexdigest()


def read_version(root: Path = ROOT):
    kv = {}
    for line in (root / "VERSION").read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#") and "=" in line:
            k, v = line.split("=", 1)
            kv[k.strip()] = v.strip()
    if not re.fullmatch(r"\d+\.\d+\.\d+", kv.get("version", "")) or not re.fullmatch(r"\d{4}-\d{2}-\d{2}", kv.get("date", "")):
        die("VERSION must hold version=MAJOR.MINOR.PATCH and date=YYYY-MM-DD")
    return kv["version"], kv["date"]


def epoch_of(date: str) -> int:
    import calendar
    import time
    return calendar.timegm(time.strptime(date, "%Y-%m-%d"))


def lock_entry(key: str, root: Path = ROOT):
    for line in (root / "tools" / "toolchain.lock").read_text(encoding="utf-8").splitlines():
        f = line.split()
        if f and not f[0].startswith("#") and f[0] == key and len(f) >= 4:
            return {"sha256": f[1], "file": f[2], "url": f[3]}
    die(f"tools/toolchain.lock has no entry {key}")


def winpath(p) -> str:
    return subprocess.run(["wslpath", "-w", str(p)], capture_output=True, text=True, check=True).stdout.strip()


def write_fixed(path: Path, data: bytes, epoch: int):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    os.utime(path, (epoch, epoch))


# ------------------------------------------------------------------------------------------------------ licence bundle
def licence_manifest(root: Path = ROOT, path: Path | None = None) -> dict:
    return json.loads((path or root / "installer" / "licenses.json").read_text(encoding="utf-8"))


def source_of(spec: str, mupdf_src: Path, root: Path) -> Path:
    kind, _, rel = spec.partition(":")
    base = {"mupdf": mupdf_src, "toolchain": TC / "llvm-mingw", "nsis": TC / "nsis", "repo": root}.get(kind)
    if base is None:
        die(f"licence source {spec!r}: unknown kind")
    p = base / rel
    if not p.is_file():
        die(f"licence source {spec!r} is not a file: {p}")
    return p


# The notices of other authors inside the MuPDF tree (WP-4.9, R5). A "notice block" is a block comment (/* ... */) or a run of // lines that holds one of these phrases.
NOTICE_MARKERS = re.compile(r"permission is hereby granted|redistribution and use in source and binary|permission to use, copy, modify|\b(mit|bsd|isc|apache)[ -](\d-clause )?licen[cs]e"
                            r"|public domain|released under a|converted from the .{0,20}licensed", re.I | re.S)
INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)


def comment_blocks(text: str) -> list:
    """The comments of a C file as [(raw text, cleaned text)]: block comments, and runs of consecutive // lines. Cleaned: the comment marks, the leading stars and the blank edges gone."""
    out = []
    for m in re.finditer(r"/\*.*?\*/", text, re.S):
        raw = m.group(0)
        lines = [re.sub(r"^[\s*]*", "", ln).rstrip(" *\t") for ln in raw[2:-2].splitlines()]
        out.append((raw, lines))
    run = []
    for ln in text.splitlines() + [""]:
        if ln.lstrip().startswith("//"):
            run.append(ln.lstrip()[2:].strip())
        elif run:
            out.append(("\n".join("//" + x for x in run), run))
            run = []
    res = []
    for raw, lines in out:
        while lines and not lines[0].strip():
            lines = lines[1:]
        while lines and not lines[-1].strip():
            lines = lines[:-1]
        res.append((raw, "\n".join(lines)))
    return res


def notice_blocks(mupdf_src: Path, rel: str, _seen: set | None = None) -> list:
    """The notices of other authors that a source file of the MuPDF tree carries or pulls in: [{"path": file that holds it, "text": cleaned text}]. Local #include "x" files are read as well
    (the public headers include/mupdf/ and the libraries under thirdparty/ are not: they have their own component). The CMap tables are generated headers without comments: an
    #include "cmaps/..." counts as the notice of the Adobe CMaps."""
    seen = _seen if _seen is not None else set()
    f = mupdf_src / rel
    if rel in seen or not f.is_file():
        return []
    seen.add(rel)
    text = f.read_text(encoding="utf-8", errors="replace")
    found = [{"path": rel, "text": t} for _, t in comment_blocks(text) if NOTICE_MARKERS.search(t) and "Artifex" not in t.split("\n", 1)[0]]
    if re.search(r'^\s*#\s*include\s+"cmaps/', text, re.M):
        found.append({"path": rel, "text": '#include "cmaps/..." (the Adobe CMap tables of resources/cmaps)'})
    for name in INCLUDE_RE.findall(text):
        if name.startswith(("mupdf/", "cmaps/", "icc/")):
            continue
        for base in (f.parent, mupdf_src / "source" / "fitz", mupdf_src / "source" / "pdf"):
            q = base / name
            if q.is_file() and str(q.resolve()).startswith(str(mupdf_src.resolve())) and "thirdparty" not in q.relative_to(mupdf_src).parts:
                found += notice_blocks(mupdf_src, str(q.relative_to(mupdf_src)).replace(os.sep, "/"), seen)
                break
    return found


def audit_linked(lm: dict, man: dict, mupdf_src: Path) -> list:
    """Every linked object that comes from the MuPDF tree must have an entry in the licence manifest (WP-4.9, R5/C148). Returns the problems, each naming the object:
    1. the source path of the object must match a `sources` glob of the component the link map files it under (and that component must exist);
    2. each notice of another author in its source file (or a header it includes) must be named by a `notices` entry of a component that has its licence file."""
    problems = []
    comps = {c["id"]: c for c in man["components"]}
    have_files = {f["name"] for f in man["files"]}
    notices = [(n, c) for c in man["components"] for n in c.get("notices", [])]
    for n, c in notices:
        for fn in c["files"]:
            if fn not in have_files:
                problems.append(f"component {c['id']} (notice in {n['path']}) names {fn}, which is not a file of the licence bundle")
    for comp in sorted(set(lm.get("components", {})) - set(comps)):                                    # 1.1: the parts that do not come from the MuPDF tree too (the runtimes of the toolchain)
        problems.append(f"the link map names {comp!r}, which has no entry in licenses.json")
    for o in lm.get("objects", []):
        comp, src = o["component"], o["source"]
        c = comps.get(comp)
        if c is None:
            problems.append(f"{o['member']} ({src}): the link map files it under {comp!r}, which has no entry in licenses.json")
            continue
        if not any(fnmatch.fnmatch(src, g) for g in c.get("sources", [])):
            problems.append(f"{o['member']} ({src}): the entry {comp!r} of licenses.json has no source pattern that covers this file")
        if comp != "mupdf":
            continue
        for b in notice_blocks(mupdf_src, src):
            if not any(n["path"] == b["path"] and n["contains"].lower() in b["text"].lower() for n, _ in notices):
                problems.append(f"{o['member']} ({src}): {b['path']} carries a notice of another author that no entry of licenses.json names: {b['text'][:70]!r}")
    return problems


def _mit_body(mupdf_src: Path) -> list:
    """The permission and warranty paragraphs of the MIT licence, as the MuPDF tree writes them (thirdparty/lcms2/LICENSE)."""
    lines = (mupdf_src / "thirdparty" / "lcms2" / "LICENSE").read_text(encoding="utf-8").splitlines()
    return lines[[i for i, ln in enumerate(lines) if ln.startswith("Permission is hereby granted")][0]:]


def _first_block(mupdf_src: Path, rel: str, needle: str) -> str:
    for _, t in comment_blocks((mupdf_src / rel).read_text(encoding="utf-8", errors="replace")):
        if needle.lower() in t.lower():
            return t
    die(f"{rel}: no comment holds {needle!r} (the MuPDF tree is not the one the licence manifest was written for)")


def generated_text(kind: str, mupdf_src: Path) -> str:
    """The texts that mkdist makes from the MuPDF tree itself. Nothing here is typed from memory: every notice is copied from a file of the tree, or
    (stripttc, whose licence text the tree does not hold) from the project's own licence file, kept in installer/extract_ttc-LICENSE.adoc."""
    out = []
    if kind == "cmaps":
        d = mupdf_src / "resources" / "cmaps"
        blocks = {}
        for f in sorted(d.iterdir()):
            lines = [ln[len("%%Copyright:"):].strip() for ln in f.read_text(encoding="latin-1").splitlines() if ln.startswith("%%Copyright:")]
            if lines:
                blocks.setdefault("\n".join(lines), []).append(f.name)
        out += ["The CMap resources compiled into MuPDF, and so into Meok.exe", "", "resources/README of the MuPDF tree says:", ""]
        out += ["    " + ln for ln in (mupdf_src / "resources" / "README").read_text(encoding="utf-8").splitlines()[:6]]
        out += ["", "Notice carried by the CMap files themselves. Each distinct text is printed once, with the CMaps that carry it.", ""]
        for text, names in sorted(blocks.items(), key=lambda kv: kv[1][0]):
            out += [f"CMaps ({len(names)}): " + ", ".join(names), ""]
            out += ["    " + ln if ln else "" for ln in text.split("\n")] + [""]
        out += ["CMaps without a notice of their own (the shared subsets made by MuPDF's scripts) are derived from the same Adobe resources and are covered by the same notice."]
    elif kind in ("musl", "open-iconic", "jam-icons"):
        rel, needle, what = {"musl": ("source/fitz/string.c", "borrowed from musl", "fz_strverscmp (strverscmp, borrowed from musl) in source/fitz/string.c"),
                             "open-iconic": ("source/pdf/annotation-icons.h", "open-iconic", "the first group of annotation icons in source/pdf/annotation-icons.h"),
                             "jam-icons": ("source/pdf/annotation-icons.h", "michaelampr/jam", "the second group of annotation icons in source/pdf/annotation-icons.h")}[kind]
        out += [what, "", f"What the MuPDF source says ({rel}):", ""] + ["    " + ln for ln in _first_block(mupdf_src, rel, needle).split("\n")]
        out += ["", "The licence is the MIT licence. The text of the upstream project is not in the MuPDF tree; the permission text below is the MIT text of thirdparty/lcms2/LICENSE of the",
                "same tree, under the copyright line quoted above.", ""]
        copyright_line = next((ln.strip() for ln in _first_block(mupdf_src, rel, needle).split("\n") if "Copyright" in ln), "")
        out += [copyright_line, ""] + _mit_body(mupdf_src)
    elif kind == "stripttc":
        out += ["The code that splits a TrueType collection (source/fitz/font.c) follows stripttc.c of the extract_ttc project.", "", "What the MuPDF source says (source/fitz/font.c):", ""]
        out += ["    " + ln for ln in _first_block(mupdf_src, "source/fitz/font.c", "stripttc").split("\n")]
        out += ["", "The MuPDF tree holds no copyright line or licence text of that project. Its README says that its C code was based on stripttc.c of the FontForge project, which",
                "names the same licence. The licence file of extract_ttc (LICENSE.adoc, https://github.com/fontist/extract_ttc):", ""]
        out += (ROOT / "installer" / "extract_ttc-LICENSE.adoc").read_text(encoding="utf-8").rstrip("\n").split("\n")
    else:
        die(f"unknown generated text {kind!r}")
    return "\r\n".join(out) + "\r\n"


def patches(root: Path = ROOT) -> list:
    return sorted((root / "third_party" / "patches").glob("*.patch"), key=lambda p: p.name)


def modifications_text(root: Path) -> str:
    out = ["MuPDF 1.28.7 as shipped in Meok is modified.", "",
           "Meok applies the patches below, in this order, to the unmodified MuPDF 1.28.7 source (patch -p1) before it builds the library that is linked into Meok.exe.",
           "This is the notice that section 5(a) of the GNU Affero General Public License asks for: the files named below were changed for Meok, on the date each patch gives.",
           "Each patch carries the same notice in its own header. The patches themselves are in the source archive, third_party/patches/.", ""]
    for p in patches(root):
        text = p.read_text(encoding="utf-8")
        first = text.splitlines()[0].strip()
        notice = next((ln.strip() for ln in text.splitlines() if ln.startswith("Modification notice")), "")
        files = sorted({ln[6:].split("\t")[0].strip() for ln in text.splitlines() if ln.startswith("+++ b/")})
        out.append(f"  {p.name}  (SHA-256 {sha256(p)})")
        out.append(f"      {first}")
        out.append(f"      files changed: {', '.join(files)}")
        if notice:
            out.append(f"      {notice}")
    out += ["", "No other change is made to MuPDF. The Producer field of a document is not altered by Meok."]
    return "\r\n".join(out) + "\r\n"


def notice_text(root: Path, version: str, mupdf_src: Path | None = None, man: dict | None = None) -> str:
    man = man or licence_manifest(root)
    ftl_year = ""
    if mupdf_src is not None:
        m = re.search(r"CHANGES BETWEEN [\d.]+ and [\d.]+ \((\d{4})-", (mupdf_src / "thirdparty" / "freetype" / "docs" / "CHANGES").read_text(encoding="utf-8", errors="replace"))
        ftl_year = m.group(1) if m else ""
    out = [f"Meok {version}", "", COPYRIGHT_MEOK, COPYRIGHT_MUPDF, "",
           "Meok is free software: you can redistribute it and modify it under the terms of the GNU Affero General Public License as published by the Free Software",
           "Foundation, either version 3 of the License, or (at your option) any later version. It is distributed in the hope that it will be useful, but WITHOUT ANY",
           "WARRANTY. The full text is in AGPL-3.0.txt.", "",
           f"Source code: the source code of Meok.exe and meok-cli.exe is the file Meok-source-{version}.zip, which is distributed beside the installer and the portable zip, in the same place,",
           "under the GNU Affero General Public License version 3 or later. It holds Meok's own source, the build scripts, the four patches to MuPDF, the MuPDF 1.28.7 source archive as it was",
           "downloaded, the licence texts and BUILDING.md, which says how to build the same program again.", "",
           IJG_SENTENCE,
           f"Portions of this software are copyright © {ftl_year or '<year>'} The FreeType Project (https://freetype.org).  All rights reserved. FreeType is used under the FreeType Project",
           "License (FTL; freetype-FTL.txt), not under its alternative, the GNU General Public License version 2.", "",
           "Meok contains the parts below. Each has its licence text in this folder.", ""]
    for c in man["components"]:
        out.append(f"  {c['name']}")
        out.append(f"      licence: {c['licence']}")
        out.append(f"      files:   {', '.join(c['files'])}")
    out += ["", "Windows fonts and other system files are used from the computer and are not part of Meok. Subsets of fonts are written into a document only when the font allows it.",
            "SumatraPDF is not part of Meok; no code, icon or string of it was copied."]
    return "\r\n".join(out) + "\r\n"


def build_licenses(dest: Path, mupdf_src: Path, root: Path, version: str, epoch: int, man: dict | None = None) -> list:
    """Writes every file of installer/licenses.json into dest (flat) and returns the file names, sorted."""
    man = man or licence_manifest(root)
    names = []
    for f in man["files"]:
        if f["from"] == "text:modifications":
            data = modifications_text(root).encode("utf-8")
        elif f["from"] == "text:notice":
            data = notice_text(root, version, mupdf_src, man).encode("utf-8")
        elif f["from"].startswith("text:"):
            data = generated_text(f["from"][5:], mupdf_src).encode("utf-8")
        elif f["from"].startswith("comment:"):
            path, _, needle = f["from"][8:].partition("@")
            data = ("\r\n".join(_first_block(mupdf_src, path, needle).split("\n")) + "\r\n").encode("utf-8")
        else:
            data = source_of(f["from"], mupdf_src, root).read_bytes()
        needle = f.get("must_contain")
        if needle and needle.encode("utf-8") not in data:
            die(f"{f['name']} (from {f['from']}) does not contain {needle!r}: it is not the licence it should be")
        write_fixed(dest / f["name"], data, epoch)
        names.append(f["name"])
    return sorted(names)


def linked_objects(root: Path, linkmap_json: Path | None) -> dict:
    """The link map of Meok.exe (tools/linkmap.py): read from a file the caller made (package.sh runs it with the private cache of each build), or made now from this repository's build."""
    if linkmap_json is not None:
        return json.loads(linkmap_json.read_text(encoding="utf-8"))
    r = subprocess.run([sys.executable, "-I", str(root / "tools" / "linkmap.py"), "--json", "--scratch", str(root / "build" / "linkmap-mkdist")], capture_output=True, text=True)
    if r.returncode != 0:
        die(f"tools/linkmap.py failed: {(r.stdout + r.stderr)[-400:]}")
    return json.loads(r.stdout)


# ------------------------------------------------------------------------------------------------------ the stage and the installer
def stage_files(stage: Path, build_out: Path, mupdf_src: Path, root: Path, version: str, epoch: int, man: dict | None = None) -> dict:
    if stage.exists():
        shutil.rmtree(stage)
    stage.mkdir(parents=True)
    for src, dst in (("Meok.exe", "Meok.exe"), ("meok-stub.exe", "meok-cli.exe")):        # decision 0017: the installed meok-cli.exe is the forwarder
        p = build_out / src
        if not p.is_file():
            die(f"{p} is missing; build it with tools/build.sh release")
        write_fixed(stage / dst, p.read_bytes(), epoch)
    readme = root / "docs" / "release" / "README-ko.txt"
    placeholder = not readme.is_file()
    write_fixed(stage / "README-ko.txt", README_PLACEHOLDER.encode("utf-8-sig") if placeholder else readme.read_bytes(), epoch)
    card = root / "docs" / "release" / CARD_NAME            # WP-4.5 (C142): the shortcut card ships beside the guide, in the installer and in the portable zip
    if not card.is_file():
        die(f"{card} is missing; run python3 tools/gen_shortcuts.py")
    write_fixed(stage / CARD_NAME, card.read_bytes(), epoch)
    lic = build_licenses(stage / "LICENSES", mupdf_src, root, version, epoch, man)
    inst = ["!macro LicInstall", '  SetOutPath "$INSTDIR\\LICENSES"']
    inst += [f'  File "${{STAGE}}\\LICENSES\\{n}"' for n in lic]
    inst += ['  SetOutPath "$INSTDIR"', "!macroend", "", "!macro LicUninstall"]
    inst += [f'  Delete "$INSTDIR\\LICENSES\\{n}"' for n in lic]
    inst += ['  RMDir "$INSTDIR\\LICENSES"', "!macroend", ""]
    write_fixed(stage / "licfiles.nsh", "\r\n".join(inst).encode("utf-8"), epoch)
    return {"licences": lic, "readme_placeholder": placeholder}


def nsis_exe(root: Path) -> Path:
    """The toolchain's NSIS, as a copy under <root>/build/nsis (NTFS). The project runs every Windows program from NTFS and never from \\wsl$ (design 7.1): from the Linux file system
    a launch of makensis.exe is much slower than from NTFS. The copy is checked against the toolchain's makensis.exe and the lock's NSIS hash each time."""
    src = TC / "nsis"
    if not (src / "makensis.exe").is_file():
        die(f"{src / 'makensis.exe'} not found; run tools/bootstrap.sh")
    dst = root / "build" / "nsis"
    want = sha256(src / "makensis.exe") + ":" + lock_entry("nsis", root)["sha256"]
    stamp = dst / ".copied-from"
    if not ((dst / "makensis.exe").is_file() and stamp.is_file() and stamp.read_text() == want):
        shutil.rmtree(dst, ignore_errors=True)
        dst.mkdir(parents=True)
        for name in ("makensis.exe", "Bin", "Include", "Plugins", "Stubs", "Contrib", "COPYING", "nsisconf.nsh"):
            if (src / name).is_dir():
                shutil.copytree(src / name, dst / name)
            elif (src / name).is_file():
                shutil.copy2(src / name, dst / name)
        stamp.write_text(want)
    return dst / "makensis.exe"


def run_makensis(stage: Path, outfile: Path, version: str, root: Path) -> str:
    exe = nsis_exe(root)
    outfile.parent.mkdir(parents=True, exist_ok=True)
    if outfile.exists():
        outfile.unlink()
    argv = [str(exe), "/V4", "/INPUTCHARSET", "UTF8", f"/DVERSION={version}", f"/DSTAGE={winpath(stage)}", f"/DOUTFILE={winpath(outfile)}", winpath(root / "installer" / "meok.nsi")]
    r = subprocess.run(argv, capture_output=True, text=True, encoding="utf-8", errors="replace", cwd=str(root))
    log = r.stdout + r.stderr
    if r.returncode != 0 or not outfile.is_file():
        sys.stderr.write(log[-3000:])
        die(f"makensis failed (exit {r.returncode})")
    return log


# ------------------------------------------------------------------------------------------------------ zips
def zip_entry(zf: zipfile.ZipFile, name: str, data: bytes, date: str, stored=False):
    y, m, d = (int(x) for x in date.split("-"))
    zi = zipfile.ZipInfo(name, date_time=(y, m, d, 0, 0, 0))
    zi.create_system = 3
    zi.external_attr = 0o100644 << 16
    zi.compress_type = zipfile.ZIP_STORED if stored else zipfile.ZIP_DEFLATED
    if stored:
        zf.writestr(zi, data)
    else:
        zf.writestr(zi, data, compresslevel=9)


def write_zip(path: Path, entries: list, date: str):
    """entries: [(name, bytes, stored)], written sorted by name."""
    with zipfile.ZipFile(path, "w") as zf:
        for name, data, stored in sorted(entries, key=lambda e: e[0]):
            zip_entry(zf, name, data, date, stored)


def make_portable(stage: Path, out: Path, version: str, date: str):
    entries = [("Meok.exe", (stage / "Meok.exe").read_bytes(), False), ("meok-cli.exe", (stage / "meok-cli.exe").read_bytes(), False),
               ("meok.portable", b"", False), ("README-ko.txt", (stage / "README-ko.txt").read_bytes(), False), (CARD_NAME, (stage / CARD_NAME).read_bytes(), False)]
    for p in sorted((stage / "LICENSES").iterdir()):
        entries.append((f"LICENSES/{p.name}", p.read_bytes(), False))
    write_zip(out, entries, date)


def expand_manifest(root: Path) -> tuple:
    """(files: sorted list of repo-relative paths, directives: list of (verb, arg)) from tools/source-manifest.txt. A line is a path, `dir/**` (every file below dir) or a
    pattern with * in the last part (files only); an `@verb arg` line is a directive. A path that does not exist, and a pattern that matches nothing, stop the build."""
    chosen, directives = set(), []
    for line in (root / "tools" / "source-manifest.txt").read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("@"):
            v, _, a = line[1:].partition(" ")
            directives.append((v, a.strip()))
            continue
        optional = line.startswith("?")                       # `?path`: it may be absent (files that another work package adds, such as docs/release)
        line = line.lstrip("?").strip()
        if line.endswith("/**"):
            base = root / line[:-3]
            hit = [p for p in base.rglob("*") if p.is_file()] if base.is_dir() else []
        elif any(ch in line for ch in "*?"):
            hit = [p for p in (root / Path(line).parent).glob(Path(line).name) if p.is_file()]
        else:
            hit = [root / line] if (root / line).is_file() else []
        if not hit and not optional:
            die(f"tools/source-manifest.txt: {line} matches nothing")
        chosen.update(str(p.relative_to(root)).replace(os.sep, "/") for p in hit if "__pycache__" not in p.parts)
    return sorted(chosen), directives


def building_md(root: Path, version: str, tarball_name: str) -> str:
    def row(k):
        e = lock_entry(k, root)
        return e
    llvm, mupdf, nsis, mm = row("llvm-mingw"), row("mupdf-src"), row("nsis"), row("micromamba")
    pl = patches(root)
    lines = [f"# Building Meok {version} from this source", "",
             "This archive is the Corresponding Source of `Meok.exe` and `meok-cli.exe` (GNU AGPL 3 or later; the texts are in the `LICENSES` folder of the release). It holds Meok's own",
             "source, the build scripts, the four patches to MuPDF and the MuPDF 1.28.7 source archive exactly as it was downloaded. The build runs on Linux (WSL is fine) and cross-compiles",
             "for 64-bit Windows with llvm-mingw. Nothing is installed with administrator rights.", "",
             "## What is where", "",
             "- `app/`, `core/`, `cli/`: the program (C11, and one C++17 file, `core/src/mk_tess.cpp`, between Meok and Tesseract). `core/data/`: the word lists that `tools/gen_tables.py` compiles into `core/src/mk_pii_name_tables.c`.",
             "- `tools/`: `bootstrap.sh` (toolchain), `build_mupdf.sh` (MuPDF), `configure.py` and `build.sh` (Meok), `check_imports.sh`, `package.sh` and `mkdist.py` (release), `toolchain.lock` (every download and its SHA-256).",
             "- `installer/`: the NSIS script `meok.nsi` and `licenses.json`, the list of licence texts that go into the release.",
             "- `LICENSES/`: the licence texts and notices of the release (the same files as in the installer and the portable zip), with `NOTICE.txt` and `MuPDF-modifications.txt`.",
             f"- `third_party/patches/`: the patches to MuPDF. `third_party/{tarball_name}`: MuPDF as downloaded.",
             "- `third_party/tessdata/`: the trained data of the text recognition, with its origin and what was changed.", "- `VERSION`: the version and the date (the date is the time stamp of every file in the release).", "",
             "## The pinned toolchain (`tools/toolchain.lock`)", "",
             f"- llvm-mingw 20261215, UCRT, Linux host: `{llvm['file']}`, SHA-256 `{llvm['sha256']}`, {llvm['url']}",
             f"- micromamba (to unpack GNU make 4.4.1 and ninja 1.13.2 from conda-forge into a private prefix): `{mm['file']}`, SHA-256 `{mm['sha256']}`",
             f"- NSIS 3.11 (its `makensis.exe` is run through the Windows interoperability of WSL): `{nsis['file']}`, SHA-256 `{nsis['sha256']}`, {nsis['url']}",
             f"- MuPDF 1.28.7: `{mupdf['file']}`, SHA-256 `{mupdf['sha256']}`, {mupdf['url']}", "",
             "`tools/bootstrap.sh` downloads each file only when it is not already in `~/.cache/meok/dl/` and refuses a file whose SHA-256 differs from the lock. To build without the network, copy",
             f"`third_party/{tarball_name}` from this archive into `~/.cache/meok/dl/` first; the other files are the toolchain's own downloads.", "",
             "## The patches to MuPDF", "",
             "`tools/build_mupdf.sh` unpacks the tarball (after checking its SHA-256) into `~/.cache/meok/src/mupdf-1.28.7` and applies, in name order, with `patch -p1`:", ""]
    lines += [f"{i + 1}. `third_party/patches/{p.name}`" for i, p in enumerate(pl)]
    lines += ["", "## Commands", "", "```", "tools/bootstrap.sh                                   # toolchain, once",
              'MEOK_XCFLAGS_EXTRA="-mguard=cf" MEOK_OUT_TAG=-cfg tools/build_mupdf.sh release   # MuPDF, with Control Flow Guard (about a minute)',
              "tools/build.sh release                               # Meok.exe, meok-cli.exe, meok-stub.exe (the installed meok-cli.exe), the development host",
              "tools/package.sh                                     # builds twice in clean caches, compares, writes dist/ with SHA256SUMS", "```", "",
              "`tools/package.sh` builds the release twice, each time from a clean cache with MuPDF compiled from the tarball, and refuses to write `dist/` unless every file of the two builds has the same SHA-256.", ""]
    return "\n".join(lines)


def make_source(root: Path, out: Path, version: str, date: str, mupdf_tarball: Path, licences: Path | None = None) -> list:
    files, directives = expand_manifest(root)
    entries = [(f"Meok-source-{version}/{f}", (root / f).read_bytes(), False) for f in files]
    if licences is not None:                                                                       # WP-4.9 (R8): AGPL 5(a) and 6: the texts and MuPDF-modifications.txt travel with the source
        entries += [(f"Meok-source-{version}/LICENSES/{p.name}", p.read_bytes(), False) for p in sorted(licences.iterdir())]
    tarball_name = lock_entry("mupdf-src", root)["file"]
    for verb, arg in directives:
        if verb == "mupdf-tarball":
            lock = lock_entry("mupdf-src", root)
            if sha256(mupdf_tarball) != lock["sha256"]:
                die(f"{mupdf_tarball} does not match tools/toolchain.lock")
            entries.append((f"Meok-source-{version}/{arg}", mupdf_tarball.read_bytes(), True))        # stored: it is a gzip file already
        elif verb == "generated" and arg == "BUILDING.md":
            entries.append((f"Meok-source-{version}/BUILDING.md", building_md(root, version, tarball_name).encode("utf-8"), False))
        else:
            die(f"tools/source-manifest.txt: unknown directive @{verb} {arg}")
    names = [e[0] for e in entries]
    if len(set(names)) != len(names):
        die("the source manifest lists a file twice")
    write_zip(out, entries, date)
    return [e[0] for e in entries]


# ------------------------------------------------------------------------------------------------------ SHA256SUMS
def write_sums(dist: Path):
    rels = sorted(str(p.relative_to(dist)).replace(os.sep, "/") for p in dist.rglob("*") if p.is_file() and p.name != "SHA256SUMS")
    text = "".join(f"{sha256(dist / r)}  {r}\n" for r in rels)
    (dist / "SHA256SUMS").write_bytes(text.encode("utf-8"))


# ------------------------------------------------------------------------------------------------------ for the tests
def default_mupdf() -> tuple:
    """(unpacked MuPDF tree, tarball) of the shared cache, read only."""
    cache = Path(os.environ.get("MEOK_CACHE", HOME / ".cache" / "meok"))
    return cache / "src" / "mupdf-1.28.7", cache / "dl" / lock_entry("mupdf-src")["file"]


def inputs_key(root: Path, build_out: Path) -> str:
    h = hashlib.sha256()
    files, _ = expand_manifest(root)
    extra = ["installer/meok.nsi", "installer/licenses.json", "tools/mkdist.py", "VERSION", "docs/release/README-ko.txt", "docs/release/" + CARD_NAME]
    for rel in sorted(set(files) | {e for e in extra if (root / e).is_file()}):
        h.update(rel.encode() + b"\0" + sha256(root / rel).encode() + b"\0")
    for n in ("Meok.exe", "meok-stub.exe"):
        h.update(n.encode() + b"\0" + sha256(build_out / n).encode() + b"\0")
    h.update(sha256(TC / "nsis" / "makensis.exe").encode())
    return h.hexdigest()


def cached_dist(root: Path, build_out: Path, cache: Path, only: str = "") -> Path:
    """A dist/ of the current inputs for the tests, kept under `cache/<key>/dist` and reused while no input changes (the installer takes seconds, the source zip a
    few more). Made under a lock, so that tests that run in several processes do not build it twice."""
    import fcntl
    cache.mkdir(parents=True, exist_ok=True)
    key = inputs_key(root, build_out)[:20]
    d = cache / key
    with open(cache / ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        if not (d / "dist" / "SHA256SUMS").is_file():
            for old in cache.iterdir():                       # an older key is of no use: the folder does not grow
                if old.is_dir() and old.name != key:
                    shutil.rmtree(old, ignore_errors=True)
            src, tar = default_mupdf()
            r = subprocess.run([sys.executable, "-I", str(Path(__file__).resolve()), "--root", str(root), "--build-out", str(build_out), "--mupdf-src", str(src),
                                "--mupdf-tarball", str(tar), "--out", str(d / "dist")] + (["--only", only] if only else []), capture_output=True, text=True)
            if r.returncode != 0:
                raise RuntimeError("mkdist failed: " + (r.stdout + r.stderr)[-800:])
    return d / "dist"


def extractor() -> Path | None:
    p = TC / "prefix-7z" / "bin" / "7zz"
    return p if p.is_file() else None


def extract_installer(dist: Path) -> Path | None:
    """The files inside the installer, read with 7-Zip (it reads NSIS 3 solid LZMA archives, the uninstaller as well) into `<dist>.work/extract`; None without 7-Zip."""
    sz = extractor()
    if sz is None:
        return None
    exe = next(dist.glob("Meok-Setup-*.exe"))
    out = dist.parent / "extract"
    if not (out / "Meok.exe").is_file():
        shutil.rmtree(out, ignore_errors=True)
        r = subprocess.run([str(sz), "x", "-y", f"-o{out}", str(exe)], capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError("7zz failed: " + (r.stdout + r.stderr)[-500:])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--build-out", required=True, type=Path)
    ap.add_argument("--mupdf-src", required=True, type=Path)
    ap.add_argument("--mupdf-tarball", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--root", type=Path, default=ROOT, help="the repository to package (default: the one this script is in)")
    ap.add_argument("--linkmap", type=Path, help="the JSON of tools/linkmap.py for this build (default: run tools/linkmap.py of --root)")
    ap.add_argument("--licenses", type=Path, help="another licence manifest than installer/licenses.json (the mutation tests of T-PKG-02 use it)")
    ap.add_argument("--only", default="", help="comma list of: installer, portable, source (default: all; LICENSES and SHA256SUMS are always written)")
    a = ap.parse_args()
    root = a.root.resolve()
    version, date = read_version(root)
    epoch = epoch_of(date)
    out = a.out.resolve()
    only = set(filter(None, a.only.split(","))) or {"installer", "portable", "source"}
    work = out.parent / (out.name + ".work")
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    man = licence_manifest(root, a.licenses.resolve() if a.licenses else None)
    problems = audit_linked(linked_objects(root, a.linkmap.resolve() if a.linkmap else None), man, a.mupdf_src.resolve())
    if problems:                                                                                   # R5: a linked part without its notice stops the release
        die("linked parts without a licence entry (installer/licenses.json):\n  " + "\n  ".join(problems))
    info = stage_files(work / "stage", a.build_out.resolve(), a.mupdf_src.resolve(), root, version, epoch, man)
    for n in info["licences"]:
        write_fixed(out / "LICENSES" / n, (work / "stage" / "LICENSES" / n).read_bytes(), epoch)
    log = ""
    if "installer" in only:
        log = run_makensis(work / "stage", out / f"Meok-Setup-{version}.exe", version, root)
        (work / "makensis.log").write_text(log, encoding="utf-8")
    if "portable" in only:
        make_portable(work / "stage", out / f"Meok-portable-{version}.zip", version, date)
    if "source" in only:
        names = make_source(root, out / f"Meok-source-{version}.zip", version, date, a.mupdf_tarball.resolve(), work / "stage" / "LICENSES")
        (work / "source-files.txt").write_text("\n".join(names) + "\n", encoding="utf-8")
    write_sums(out)
    json.dump({"version": version, "date": date, "readme_placeholder": info["readme_placeholder"], "licences": info["licences"]}, open(work / "info.json", "w", encoding="utf-8"), indent=1)
    print(f"mkdist: {out} ({', '.join(sorted(p.name for p in out.iterdir()))})")


if __name__ == "__main__":
    main()
