#!/usr/bin/env bash
# Build trimmed MuPDF 1.28.7 static libraries for Windows x86_64 (design 7.3), cross-compiled with llvm-mingw.
#
#   tools/build_mupdf.sh              build both configurations: release (-O2) and small (-Os)
#   tools/build_mupdf.sh small        build only the named configuration(s)
#
# Source tree : $MEOK_CACHE/src/mupdf-1.28.7        (unpacked on the Linux FS, never on /mnt/c)
# Output      : $MEOK_CACHE/build/mupdf-<config>/   libmupdf.a, libmupdf-third.a, BUILD_INFO.txt, build.log
# Headers     : $MEOK_CACHE/src/mupdf-1.28.7/include
# Experiments: MEOK_XCFLAGS_EXTRA="-mguard=cf" MEOK_OUT_TAG=-cfg builds into mupdf-<config>-cfg with extra compiler flags
#              (both variables are part of the stamp; leave unset for the real libs).
# Idempotent  : a stamp of (source hash, compiler, flags) is kept per configuration; unchanged means nothing runs.
# Needs       : tools/bootstrap.sh run first. MuPDF source patches only when unavoidable, each with a reason and an upstream
#               reference (design 7.3): third_party/patches/*.patch, applied in name order (decision 0007).
set -euo pipefail
umask 022

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
LOCK=${MEOK_LOCK:-$SCRIPT_DIR/toolchain.lock}
TC=${MEOK_TOOLCHAIN:-$HOME/.local/share/meok-toolchain}
CACHE=${MEOK_CACHE:-$HOME/.cache/meok}
SRC=$CACHE/src/mupdf-1.28.7
JOBS=${MEOK_JOBS:-$(nproc)}
XCFLAGS_EXTRA=${MEOK_XCFLAGS_EXTRA:-}
OUT_TAG=${MEOK_OUT_TAG:-}

say() { printf '%s\n' "$*"; }
die() { printf 'build_mupdf: ERROR: %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" -ne 0 ] || die "refusing to run as root (uid 0)"
[ -f "$TC/env.sh" ] || die "toolchain not found at $TC; run tools/bootstrap.sh first"
# shellcheck disable=SC1091
. "$TC/env.sh"
for t in x86_64-w64-mingw32-clang x86_64-w64-mingw32-clang++ llvm-ar make; do
  command -v "$t" >/dev/null 2>&1 || die "$t not on PATH after sourcing $TC/env.sh; re-run tools/bootstrap.sh"
done
case "$SRC" in /mnt/*) die "source tree must live on the Linux file system, not $SRC" ;; esac

CONFIGS=("$@"); [ ${#CONFIGS[@]} -gt 0 ] || CONFIGS=(release small)
for c in "${CONFIGS[@]}"; do case "$c" in release|small) ;; *) die "unknown configuration '$c' (release|small)";; esac; done

# ---------------------------------------------------------------- source tree
TARBALL_SHA=$(awk '$1 == "mupdf-src" { print $2 }' "$LOCK")
TARBALL=$CACHE/dl/$(awk '$1 == "mupdf-src" { print $3 }' "$LOCK")
[ -f "$TARBALL" ] || die "$TARBALL missing; run tools/bootstrap.sh first"
[ "$(sha256sum "$TARBALL" | awk '{print $1}')" = "$TARBALL_SHA" ] || die "$TARBALL does not match tools/toolchain.lock"
# Meok's patches to MuPDF (decision 0007): third_party/patches/*.patch, applied in name order with patch -p1. Their
# combined hash is recorded in the source tree and is part of every build stamp, so a change of patches rebuilds the libs.
PATCH_DIR=$SCRIPT_DIR/../third_party/patches
PATCHES=(); while IFS= read -r f; do PATCHES+=("$f"); done < <(find "$PATCH_DIR" -maxdepth 1 -name '*.patch' 2>/dev/null | LC_ALL=C sort)
if [ ${#PATCHES[@]} -gt 0 ]; then PATCHES_SHA=$(cat "${PATCHES[@]}" | sha256sum | awk '{print $1}'); else PATCHES_SHA=none; fi
apply_patches() {   # $1 = source tree
  local f
  for f in "${PATCHES[@]}"; do
    patch -p1 --forward --batch --quiet -d "$1" < "$f" || die "patch $(basename "$f") does not apply to $1"
    say "source: applied $(basename "$f")"
  done
  printf '%s\n' "$PATCHES_SHA" > "$1/.meok-patches-sha256"
}
have_patches=$(cat "$SRC/.meok-patches-sha256" 2>/dev/null || echo none)
if [ -f "$SRC/.meok-src-sha256" ] && [ "$(cat "$SRC/.meok-src-sha256")" = "$TARBALL_SHA" ] && [ "$have_patches" = "$PATCHES_SHA" ]; then
  say "source: $SRC (unpacked, hash matches lock, patches $PATCHES_SHA)"
elif [ -f "$SRC/.meok-src-sha256" ] && [ "$(cat "$SRC/.meok-src-sha256")" = "$TARBALL_SHA" ] && [ "$have_patches" = none ]; then
  # Pristine tree without patches: patch in place, so that headers never disappear under a concurrent compile.
  say "source: patching the unpacked tree in place"
  apply_patches "$SRC"
else
  say "source: unpacking MuPDF 1.28.7 to $SRC"
  rm -rf "$SRC" "$SRC.tmp"; mkdir -p "$SRC.tmp"
  tar -xzf "$TARBALL" -C "$SRC.tmp" --strip-components=1
  [ -f "$SRC.tmp/include/mupdf/fitz/version.h" ] || die "unexpected tarball layout"
  printf '%s\n' "$TARBALL_SHA" > "$SRC.tmp/.meok-src-sha256"
  apply_patches "$SRC.tmp"
  mv "$SRC.tmp" "$SRC"
fi
grep -q 'FZ_VERSION "1.28.7"' "$SRC/include/mupdf/fitz/version.h" || die "source tree is not MuPDF 1.28.7"

# ---------------------------------------------------------------- flags (design 7.3, each checked against 1.28.7 Makerules/config.h)
# Make switches (Makerules/Makefile): html=no also drops HarfBuzz, gumbo and cmark-gfm from the build and sets
# FZ_ENABLE_HTML_ENGINE=0 and the HTML-family macros; mujs=no, xps=no, svg=no, brotli=no, extract=no skip those
# sources and thirdparty trees. barcode=no and tesseract=no are accepted but are no-ops (only =yes is tested).
MAKE_VARS=(
  OS=mingw-cross
  CC=x86_64-w64-mingw32-clang CXX=x86_64-w64-mingw32-clang++ AR=llvm-ar
  HAVE_X11=no HAVE_GLUT=no HAVE_OBJCOPY=no HAVE_LIBCRYPTO=no HAVE_CURL=no HAVE_PTHREAD=no
  brotli=no extract=no barcode=no tesseract=no
  html=no mujs=no xps=no svg=no
)
# Macro switches, as in design 7.3 (all are tested by include/mupdf/fitz/config.h or the Makefile font filters), except
# that -DTOFU_NOTO, -DTOFU_SYMBOL and -DTOFU_EMOJI are dropped: source/fitz/noto.c derives all three from -DTOFU and
# warns 'macro redefined' when they are also given; -DTOFU_HISTORIC is dropped because nothing in 1.28.7 tests it
# (it appears only in a config.h comment). The set of bundled fonts is unchanged (see build-notes.md).
# -ffunction-sections/-fdata-sections are already added by Makerules; kept for explicitness (harmless duplicate).
XCFLAGS_STR="-march=x86-64-v2 -ffunction-sections -fdata-sections \
 -DTOFU -DTOFU_CJK -DTOFU_SIL \
 -DFZ_ENABLE_XPS=0 -DFZ_ENABLE_SVG=0 -DFZ_ENABLE_CBZ=0 -DFZ_ENABLE_IMG=0 \
 -DFZ_ENABLE_HTML=0 -DFZ_ENABLE_MD=0 -DFZ_ENABLE_EPUB=0 -DFZ_ENABLE_FB2=0 -DFZ_ENABLE_MOBI=0 \
 -DFZ_ENABLE_TXT=0 -DFZ_ENABLE_OFFICE=0 \
 -DFZ_ENABLE_OCR_OUTPUT=0 -DFZ_ENABLE_DOCX_OUTPUT=0 -DFZ_ENABLE_ODT_OUTPUT=0 \
 -DFZ_ENABLE_JS=0 -DFZ_ENABLE_BARCODE=0 -DFZ_ENABLE_BROTLI=0"
# FZ_ENABLE_ICC is left at its default (1): decision 0004 (CMYK parity with the reference renderer, +519 KiB).
XCFLAGS_STR=$(printf '%s' "$XCFLAGS_STR $XCFLAGS_EXTRA" | tr -s ' ' | sed 's/ *$//')

# WP-3.2 (the flag matrix, docs/build-notes.md): `release` is -O2 in MuPDF's Makerules. The objects below are compiled -Os instead (-0.16 MB in Meok.exe), because the A/B times
# of B12, B13, B14, B15 and B19 scenario A did not move beyond the noise of an A/A run:
#   source/fitz  every object except the rendering, decoding and stream objects (FITZ_O2_RE): the structured-text engine, the devices, output, archives, strings
#   OpenJPEG     the JPEG 2000 decoder (a decode A/B on 20 generated pages of 1600 x 2200 pixels: no change)
# Everything else stays -O2: source/pdf (text extraction and the redaction pass: +3 to 6%), FreeType, libjpeg, lcms2, zlib, jbig2dec and the fitz objects of FITZ_O2_RE.
# The `small` configuration is -Os throughout and takes no patterns. The list is part of the build stamp, so changing it rebuilds the libraries. A pattern is relative
# to the build directory: `thirdparty/openjpeg/%` is every object under thirdparty/openjpeg; a plain name is one object.
FITZ_O2_RE='^(draw-.*|pixmap|load-.*|image|colorspace|halftone|filter-.*|bitmap|glyph|font|ftoutline|stream-.*|compress.*|deflate|pipeline|separation|shade.*)$'
OS_PATTERNS=('thirdparty/openjpeg/%')
for f in "$SRC"/source/fitz/*.c; do b=$(basename "$f" .c); [[ $b =~ $FITZ_O2_RE ]] || OS_PATTERNS+=("source/fitz/$b"); done
OPT_MK_NAME=meok-opt.mk
write_opt_mk() {   # $1 = file to write: pattern-specific variables that are read after MuPDF's own Makefile (make -f Makefile -f $1)
  { echo "# generated by tools/build_mupdf.sh (WP-3.2): the objects that are compiled -Os; CFLAGS is MuPDF's, -Os comes last and wins"
    local p; for p in "${OS_PATTERNS[@]}"; do printf '$(OUT)/%s.o : CFLAGS += -Os\n' "$p"; done; } > "$1"
}

CLANG_VER=$(x86_64-w64-mingw32-clang --version | sed -n 1p)
MAKE_VER=$(make --version | sed -n 1p)

build_one() {
  local cfg=$1 out=$CACHE/build/mupdf-$1$OUT_TAG stamp want t0 t1 os_list=""
  [ "$cfg" != release ] || os_list="${OS_PATTERNS[*]}"      # the per-group -Os of WP-3.2 applies to `release` only; `small` is -Os everywhere
  want=$(printf '%s\n' "src=$TARBALL_SHA" "patches=$PATCHES_SHA" "cfg=$cfg" "cc=$CLANG_VER" "make=$MAKE_VER" "vars=${MAKE_VARS[*]}" "xcflags=$XCFLAGS_STR" "os=$os_list" | sha256sum | awk '{print $1}')
  stamp=$out/.meok-build-stamp
  if [ -f "$out/libmupdf.a" ] && [ -f "$out/libmupdf-third.a" ] && [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$want" ]; then
    say "[$cfg] up to date: $out"
    return 0
  fi
  say "[$cfg] building into $out (jobs=$JOBS)"
  # Build beside the old libs and swap at the end, so a link running elsewhere never finds them missing.
  local final=$out; out=$final.new
  rm -rf "$out"; mkdir -p "$out"
  t0=$(date +%s.%N)
  local mkfiles=()
  if [ -n "$os_list" ]; then write_opt_mk "$out/$OPT_MK_NAME"; mkfiles=(-f Makefile -f "$out/$OPT_MK_NAME"); fi
  if ! make -C "$SRC" "${mkfiles[@]}" -j"$JOBS" "${MAKE_VARS[@]}" build="$cfg" OUT="$out" XCFLAGS="$XCFLAGS_STR" libs >"$out/build.log" 2>&1; then
    tail -n 40 "$out/build.log" >&2
    die "make failed for $cfg (full log: $out/build.log)"
  fi
  t1=$(date +%s.%N)
  [ -f "$out/libmupdf.a" ] && [ -f "$out/libmupdf-third.a" ] || die "libs missing after build ($cfg)"
  local secs; secs=$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.1f", b - a }')
  {
    echo "config        : $cfg"
    echo "built (KST)   : $(TZ=Asia/Seoul date '+%F %T')"
    echo "build seconds : $secs (wall, make -j$JOBS)"
    echo "source sha256 : $TARBALL_SHA"
    echo "patches sha256: $PATCHES_SHA ($(for f in "${PATCHES[@]}"; do basename "$f"; done | tr '\n' ' '))"
    echo "compiler      : $CLANG_VER"
    echo "make          : $MAKE_VER"
    echo "make vars     : ${MAKE_VARS[*]}"
    echo "XCFLAGS       : $XCFLAGS_STR"
    echo "-Os patterns  : ${os_list:-none, the level of the configuration}"
    echo "libmupdf.a        : $(stat -c %s "$out/libmupdf.a") bytes"
    echo "libmupdf-third.a  : $(stat -c %s "$out/libmupdf-third.a") bytes"
    echo "warnings in log   : $(grep -c 'warning:' "$out/build.log" || true)"
  } > "$out/BUILD_INFO.txt"
  printf '%s\n' "$want" > "$out/.meok-build-stamp"
  rm -rf "$final.old"; [ -d "$final" ] && mv "$final" "$final.old"; mv "$out" "$final"; rm -rf "$final.old"; out=$final
  say "[$cfg] done in ${secs}s: libmupdf.a $(stat -c %s "$out/libmupdf.a") B, libmupdf-third.a $(stat -c %s "$out/libmupdf-third.a") B"
}

for c in "${CONFIGS[@]}"; do build_one "$c"; done
say "headers: $SRC/include"
say "libs   : $CACHE/build/mupdf-<config>$OUT_TAG/{libmupdf.a,libmupdf-third.a}"
