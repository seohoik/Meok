#!/usr/bin/env python3
"""linkmap.py: which components are really linked into Meok.exe (WP-4.2, carried item C43; design 11.2 asks for the link map, not a list from memory).

    python3 -I tools/linkmap.py [--config release] [--json]

Relinks Meok.exe once more with the very same command ninja uses, adding -Wl,-Map to a scratch file, checks that the result is byte for byte the product, and reads the map:
every object that went into the image is attributed to a component: `meok` (obj/...), `mupdf` (source/...), one `thirdparty/<lib>` library each (freetype, jbig2dec, lcms2, libjpeg,
openjpeg, zlib, tesseract, leptonica), `libcxx` (the C++ library with its ABI and unwind parts), `winpthreads`, `fonts-urw` (the base-35 fonts compiled into the image), `mingw-w64` (the C runtime) or `compiler-rt` (the builtins). An archive member is looked up by its name in the MuPDF
build tree; a name that two components share is resolved by the symbols the map shows under it (WP-4.9: the objects of one name that really are linked are all reported).
An object that cannot be attributed at all is listed under `unattributed` and is an error for the test that reads this output.
WP-4.9 (R5, C148): `objects` lists every linked object that comes from the MuPDF tree with its source file (`source/fitz/ucdn.c`, `thirdparty/freetype/...`, `resources/fonts/urw/...`):
tools/mkdist.py maps each source file to a licence entry of installer/licenses.json and fails for an object that has none. Nothing is written into the build or into the shared cache; the scratch files go to --scratch (default: a folder under build/linkmap of this repository)."""
import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent
HOME = Path.home()
TC = Path(os.environ.get("MEOK_TOOLCHAIN", HOME / ".local" / "share" / "meok-toolchain"))
CACHE = Path(os.environ.get("MEOK_CACHE", HOME / ".cache" / "meok"))


def env():
    e = dict(os.environ)
    e["PATH"] = f"{TC / 'llvm-mingw' / 'bin'}:{TC / 'prefix' / 'bin'}:" + e.get("PATH", "")
    return e


def ensure_dir(p: Path) -> Path:
    p.mkdir(parents=True, exist_ok=True)
    return p


def component_of_dir(rel: str) -> str:
    parts = rel.split("/")
    if parts[0] == "thirdparty":
        return parts[1]
    if parts[0] == "generated" and len(parts) > 3 and parts[1] == "resources" and parts[2] == "fonts":
        return "fonts-" + parts[3]
    if parts[0] == "generated":
        return "generated-" + "-".join(parts[1:3])
    return "mupdf"


def run(config="release", scratch=None):
    cr = subprocess.run([sys.executable, "-I", str(ROOT / "tools" / "configure.py"), config], capture_output=True, text=True, env=env())
    if cr.returncode != 0:
        raise SystemExit(f"linkmap: tools/configure.py {config} failed (exit {cr.returncode}): {(cr.stderr or cr.stdout)[-600:]}")
    out = cr.stdout
    kv = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
    builddir = Path(kv["builddir"])
    libs = Path(os.environ.get("MEOK_MUPDF_LIBS", CACHE / "build" / "mupdf-release-cfg"))
    src = CACHE / "src" / "mupdf-1.28.7"
    nr = subprocess.run(["ninja", "-t", "commands", "Meok.exe"], cwd=builddir, capture_output=True, text=True, env=env())
    if nr.returncode != 0:
        raise SystemExit(f"linkmap: ninja could not list the commands of Meok.exe in {builddir}: {(nr.stderr or nr.stdout)[-600:]}")
    cmds = nr.stdout.strip().splitlines()
    link = cmds[-1]
    if " -o Meok.exe" not in link:
        raise SystemExit("linkmap: the link command of Meok.exe has an unexpected shape")
    scratch = Path(scratch) if scratch else Path(tempfile.mkdtemp(prefix="linkmap-", dir=str(ensure_dir(ROOT / "build" / "linkmap"))))
    scratch.mkdir(parents=True, exist_ok=True)
    exe, mapf = scratch / "Meok-map.exe", scratch / "Meok.map"
    cmd = link.replace(" -o Meok.exe", f" -o {exe} -Wl,-Map={mapf}")
    r = subprocess.run(cmd, shell=True, cwd=builddir, capture_output=True, text=True, env=env())
    if r.returncode != 0:
        raise SystemExit(f"linkmap: the relink failed: {r.stderr[-500:]}")
    same = exe.read_bytes() == (builddir / "Meok.exe").read_bytes()
    # names of the objects of every component, from the MuPDF build tree and from libmeokcore.a: name -> [(path relative to the libs folder, component)]
    byname = {}
    for o in libs.rglob("*.o"):
        rel = str(o.relative_to(libs)).replace(os.sep, "/")
        byname.setdefault(o.name, []).append((rel, component_of_dir(rel)))
    core = subprocess.run(["llvm-ar", "t", "libmeokcore.a"], cwd=builddir, capture_output=True, text=True, env=env()).stdout.split()
    runtime = {}                                                    # the map names a member of a toolchain library without its library
    for lib, cc in (("libc++.a", "libcxx"), ("libc++abi.a", "libcxx"), ("libunwind.a", "libcxx"), ("libwinpthread.a", "winpthreads")):
        for o in subprocess.run(["llvm-ar", "t", str(TC / "llvm-mingw" / "x86_64-w64-mingw32" / "lib" / lib)], capture_output=True, text=True, env=env()).stdout.split():
            runtime.setdefault(o.replace("\\", "/").split("/")[-1], cc)
    members, syms, cur = set(), {}, None
    for line in mapf.read_text(encoding="utf-8", errors="replace").splitlines():
        m = re.match(r"^[0-9a-f]{8} [0-9a-f]{8}\s+\d+\s{1,12}(\S.*?):\(", line)                # an input section; the symbols under it stand further to the right, and a C++ name can hold ":(" too
        if m:
            cur = m.group(1)
            members.add(cur)
            continue
        m = re.match(r"^[0-9a-f]{8} [0-9a-f]{8}\s+\d+\s{13,}(\S+)\s*$", line)          # a symbol listed under the input section above
        if m and cur:
            syms.setdefault(cur, set()).add(m.group(1))
    comp, objects, unattributed = {}, [], []
    for mem in sorted(members):
        base = mem.replace("\\", "/").split("/")[-1]
        if mem.startswith("obj/") or base in core:
            c = "meok"
        elif base in runtime:                                       # 1.1: the runtime of the C++ parts (the text recognition)
            c = runtime[base]
        elif "/llvm-mingw/" in mem or re.match(r"lib64_lib(mingw32|mingwex|ucrt_extra)_a-", base):
            c = "mingw-w64"
        elif base.endswith(".obj"):
            c = "compiler-rt"
        elif base in byname:
            cands = byname[base]
            if len(cands) > 1:                                  # one name, several objects (compress.o, image.o): the ones that define a symbol the map shows
                hit = [cd for cd in cands if syms.get(mem, set()) & defined_symbols(libs / cd[0])]
                cands = hit or cands                            # no symbol decides: all of them count as linked (the safe reading for a licence check)
            for rel, cc in cands:
                comp.setdefault(cc, []).append(base)
                objects.append({"member": base, "object": rel, "source": source_of_object(rel, src), "component": cc})
            continue
        else:
            unattributed.append(mem)
            continue
        comp.setdefault(c, []).append(base)
    return {"config": config, "relink_equals_product": same, "members": len(members), "components": {k: len(set(v)) for k, v in sorted(comp.items())},
            "examples": {k: sorted(set(v))[:3] for k, v in sorted(comp.items())}, "ambiguous": [], "unattributed": unattributed, "objects": sorted(objects, key=lambda o: o["object"]), "scratch": str(scratch)}


def defined_symbols(obj: Path) -> set:
    r = subprocess.run(["llvm-nm", "--defined-only", "-g", str(obj)], capture_output=True, text=True, env=env())
    return {ln.split()[-1] for ln in r.stdout.splitlines() if ln.strip()}


def source_of_object(rel: str, tree: Path) -> str:
    """The path of the source file, relative to the MuPDF tree, that an object of the build tree (relative to the libs folder) was compiled from. The build tree mirrors the source tree
    (`source/fitz/ucdn.o` from `source/fitz/ucdn.c`); `generated/resources/fonts/urw/X.cff.o` is made from `resources/fonts/urw/X.cff`."""
    if rel.startswith("generated/"):
        rel = rel[len("generated/"):]
    for ext in (".cpp", ".cc"):                                    # the C++ files of Tesseract and MuPDF's own piece between the two
        if (tree / (rel[:-2] + ext)).is_file():
            return rel[:-2] + ext
    return rel[:-2] + (".c" if not re.search(r"\.(cff|ttf|otf|zip|bin)\.o$", rel) else "")


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--config", default="release")
    ap.add_argument("--scratch")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    res = run(a.config, a.scratch)
    print(json.dumps(res, indent=1) if a.json else "\n".join(f"{k:14} {v:4} objects" for k, v in res["components"].items()) + f"\nrelink equals product: {res['relink_equals_product']}; unattributed {len(res['unattributed'])}")
