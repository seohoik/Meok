#!/usr/bin/env bash
# Build the release twice from clean caches and write dist/ (design 7.6, 10, 11.2; WP-4.1 and WP-4.2).
#
#   tools/package.sh [--out DIR] [--keep]
#
# 1. Two private caches, MEOK_CACHE=$HOME/.cache/meok-package/a and .../b (they live on the Linux file system: MuPDF's source tree must), each holding only the MuPDF tarball (a copy
#    of the pinned file of the shared cache, checked against tools/toolchain.lock). Each is built from nothing: MuPDF is unpacked, patched and compiled from source
#    (tools/build_mupdf.sh release, with Control Flow Guard), then Meok is built (tools/build.sh release) from a copy of the source tree into its own output folder (build/package/<a|b>,
#    on NTFS: the installer is made there by a Windows program). The shared cache is only read.
# 2. Every product of the two builds is compared by SHA-256 (T-BLD-02 extended to dist/). A difference stops the script before anything is written to --out.
# 3. tools/mkdist.py makes dist/ from each build, into <work>/a/dist and <work>/b/dist: the installer, the portable zip, the source zip, LICENSES/ and SHA256SUMS. The two dist
#    folders are compared byte for byte; a difference stops the script.
# 4. The first one is copied to --out (default: dist/ of this repository). VERSION is not changed here: the person who releases sets it.
# The private caches (~/.cache/meok-package) and the work folder (build/package) are deleted at the end unless --keep is given. Needs the toolchain (tools/bootstrap.sh); never uses sudo; refuses to run as root.
set -euo pipefail
umask 022

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(dirname "$SCRIPT_DIR")
OUT=$ROOT/dist; KEEP=0
while [ $# -gt 0 ]; do
  case "$1" in
    --out) OUT=$2; shift 2 ;;
    --keep) KEEP=1; shift ;;
    *) echo "usage: tools/package.sh [--out DIR] [--keep]" >&2; exit 1 ;;
  esac
done
[ "$(id -u)" -ne 0 ] || { echo "package: refusing to run as root (uid 0)" >&2; exit 1; }
TC=${MEOK_TOOLCHAIN:-$HOME/.local/share/meok-toolchain}
SHARED=${MEOK_CACHE:-$HOME/.cache/meok}
[ -f "$TC/env.sh" ] || { echo "package: toolchain not found at $TC; run tools/bootstrap.sh" >&2; exit 1; }
LOCK=$SCRIPT_DIR/toolchain.lock
TARBALL_NAME=$(awk '$1 == "mupdf-src" { print $3 }' "$LOCK")
TARBALL_SHA=$(awk '$1 == "mupdf-src" { print $2 }' "$LOCK")
SRC_TARBALL=$SHARED/dl/$TARBALL_NAME
[ -f "$SRC_TARBALL" ] || { echo "package: $SRC_TARBALL missing; run tools/bootstrap.sh" >&2; exit 1; }
[ "$(sha256sum "$SRC_TARBALL" | awk '{print $1}')" = "$TARBALL_SHA" ] || { echo "package: $SRC_TARBALL does not match tools/toolchain.lock" >&2; exit 1; }

WORK=$ROOT/build/package
CACHES=${MEOK_PACKAGE_CACHE:-$HOME/.cache/meok-package}
rm -rf "$WORK" "$CACHES"; mkdir -p "$WORK" "$CACHES"
t0=$(date +%s)
say() { printf '[%ss] %s\n' "$(( $(date +%s) - t0 ))" "$*"; }
cleanup() { if [ "$KEEP" = 0 ]; then rm -rf "$WORK" "$CACHES"; fi; }
trap cleanup EXIT

for side in a b; do
  d=$WORK/$side; cache=$CACHES/$side
  mkdir -p "$cache/dl" "$d/out"
  cp "$SRC_TARBALL" "$cache/dl/$TARBALL_NAME"
  say "build $side: MuPDF from source into $cache"
  ( export MEOK_CACHE="$cache" MEOK_XCFLAGS_EXTRA="-mguard=cf" MEOK_OUT_TAG=-cfg; "$SCRIPT_DIR/build_mupdf.sh" release >"$d/mupdf.log" 2>&1 ) \
    || { tail -n 30 "$d/mupdf.log" >&2; echo "package: the MuPDF build $side failed" >&2; exit 1; }
  say "build $side: Meok"
  # Meok builds into its own build/out/release: a private worktree copy of the tree keeps the two builds, and the tree's own build/out, apart.
  mkdir -p "$d/tree"
  ( cd "$ROOT" && python3 -I - "$ROOT" "$d/tree" <<'PY'
import os, shutil, sys
src, dst = sys.argv[1], sys.argv[2]
for top in ("app", "cli", "core", "installer", "third_party", "tools", os.path.join("docs", "release")):
    if os.path.isdir(os.path.join(src, top)):                                  # docs/release exists once the guide is merged
        shutil.copytree(os.path.join(src, top), os.path.join(dst, top), ignore=shutil.ignore_patterns("bench", "__pycache__"))
shutil.copy(os.path.join(src, "VERSION"), os.path.join(dst, "VERSION"))
PY
  )
  ( export MEOK_CACHE="$cache"; cd "$d/tree" && ./tools/build.sh release >"$d/build.log" 2>&1 ) || { tail -n 30 "$d/build.log" >&2; echo "package: the Meok build $side failed" >&2; exit 1; }
  for f in Meok.exe meok-cli.exe meokdev.dll meok-devhost.exe meok-stub.exe; do cp "$d/tree/build/out/release/$f" "$d/out/$f"; done
done

say "compare the two builds"
bad=0
for f in Meok.exe meok-cli.exe meokdev.dll meok-devhost.exe meok-stub.exe; do
  ha=$(sha256sum "$WORK/a/out/$f" | awk '{print $1}'); hb=$(sha256sum "$WORK/b/out/$f" | awk '{print $1}')
  if [ "$ha" = "$hb" ]; then printf '  same   %-18s %s\n' "$f" "${ha:0:16}"; else printf '  DIFFER %-18s %s %s\n' "$f" "${ha:0:16}" "${hb:0:16}"; bad=1; fi
done
[ "$bad" = 0 ] || { echo "package: the two builds differ; nothing was written to $OUT" >&2; exit 1; }

for side in a b; do
  say "dist $side"
  # WP-4.9 (R5, C148): the link map of this build (tools/linkmap.py of the tree copy, with this side's private cache) tells mkdist which objects are linked; mkdist stops for one without a licence entry
  # (twice: configure.py failed once, for no reason that could be found again, while it wrote into the NTFS tree; linkmap.py now prints why it failed)
  ( export MEOK_CACHE="$CACHES/$side"; python3 -I "$WORK/$side/tree/tools/linkmap.py" --json --scratch "$WORK/$side/linkmap" >"$WORK/$side/linkmap.json" 2>"$WORK/$side/linkmap.err" \
      || { sleep 2; python3 -I "$WORK/$side/tree/tools/linkmap.py" --json --scratch "$WORK/$side/linkmap" >"$WORK/$side/linkmap.json" 2>>"$WORK/$side/linkmap.err"; } ) \
    || { cat "$WORK/$side/linkmap.err" >&2; echo "package: the link map of build $side failed" >&2; exit 1; }
  python3 -I "$SCRIPT_DIR/mkdist.py" --root "$WORK/$side/tree" --build-out "$WORK/$side/out" --mupdf-src "$CACHES/$side/src/mupdf-1.28.7" --linkmap "$WORK/$side/linkmap.json" \
    --mupdf-tarball "$CACHES/$side/dl/$TARBALL_NAME" --out "$WORK/$side/dist" >"$WORK/$side/mkdist.log" 2>&1 || { cat "$WORK/$side/mkdist.log" >&2; echo "package: mkdist $side failed" >&2; exit 1; }
done
say "compare the two dist folders"
if ! diff -r -q "$WORK/a/dist" "$WORK/b/dist" >"$WORK/dist.diff"; then cat "$WORK/dist.diff" >&2; echo "package: the two dist folders differ; nothing was written to $OUT" >&2; exit 1; fi
( cd "$WORK/a/dist" && sha256sum -c SHA256SUMS >/dev/null ) || { echo "package: SHA256SUMS does not check" >&2; exit 1; }

# WP-4.9 (R14): the import check also runs on the installer, uninstall.exe and the NSIS plug-ins (extracted with the toolchain's 7-Zip into build/out/package-imports)
say "import check of the installer, uninstall.exe and the NSIS plug-ins"
SZ=$TC/prefix-7z/bin/7zz
[ -x "$SZ" ] || { echo "package: 7-Zip not found at $SZ (tools/bootstrap.sh installs it)" >&2; exit 1; }
XI=$ROOT/build/out/package-imports; rm -rf "$XI"; mkdir -p "$XI"
"$SZ" x -y -o"$XI" "$WORK"/a/dist/Meok-Setup-*.exe >/dev/null || { echo "package: 7-Zip could not read the installer" >&2; exit 1; }
imports=( "$WORK"/a/dist/Meok-Setup-*.exe "$XI/uninstall.exe" "$XI"/'$PLUGINSDIR'/*.dll )
[ "${#imports[@]}" -ge 4 ] || { echo "package: expected the installer, uninstall.exe and at least two plug-ins; found ${#imports[@]} files" >&2; exit 1; }
"$SCRIPT_DIR/check_imports.sh" "${imports[@]}" | sed "s|$WORK/a/dist/||; s|$XI/||" || { echo "package: the import check failed" >&2; exit 1; }
# the export scan of the release files: the generic terms always, the release manager's term file when it is there (MEOK_EXPORT_TERMS or build/out/export-terms.txt)
say "export scan"
GEN=$ROOT/build/out/export-generic-terms.txt
# (/home/runner/work/llvm-mingw/ is where the toolchain's own release was built: its C++ runtime names its source files in messages, and every C++ program made with it holds them)
printf '%s\n' 're:(?i)[A-Z]:\\(Users|Documents and Settings)\\[A-Za-z0-9_. -]+\\' 're:/mnt/[a-z]/' 're:/home/(?!runner/work/llvm-mingw/)[a-z]' > "$GEN"
VERSION_NOW=$(awk -F= '$1 ~ /^version/ { gsub(/ /, "", $2); print $2 }' "$ROOT/VERSION")
for tf in "$GEN" "${MEOK_EXPORT_TERMS:-$ROOT/build/out/export-terms.txt}"; do
  [ -f "$tf" ] || { echo "  (no term file $tf)"; continue; }
  allow=(); [ "$tf" != "$GEN" ] && [ -f "${MEOK_EXPORT_ALLOW:-$ROOT/build/out/export-allow.txt}" ] && allow=(--allow "${MEOK_EXPORT_ALLOW:-$ROOT/build/out/export-allow.txt}")      # reviewed coincidences of the release manager's terms (a short term inside binary table data); an allow entry that allows nothing is an error, so the generic terms never get it
  python3 -I "$SCRIPT_DIR/scan_export.py" --terms "$tf" "${allow[@]}" "$WORK/a/dist/Meok-source-$VERSION_NOW.zip" "$WORK/a/dist/Meok-portable-$VERSION_NOW.zip" "$WORK/a/dist/LICENSES" "$XI" \
    | grep -aE "files, [0-9]+ hits|^  " | sed "s|$WORK/a/dist/||g" || { echo "package: the export scan found something (term file $tf)" >&2; exit 1; }
done

rm -rf "$OUT"; mkdir -p "$(dirname "$OUT")"; cp -r "$WORK/a/dist" "$OUT"
say "done: $OUT"
cat "$OUT/SHA256SUMS"
echo "sizes (bytes):"; ( cd "$OUT" && stat -c '  %s  %n' Meok-Setup-*.exe Meok-portable-*.zip Meok-source-*.zip )
