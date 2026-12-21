#!/usr/bin/env bash
# Build Meok (design 7.4).
#
#   tools/build.sh [debug|release] [--stub]
#
# configure.py writes <cache>/build/<config>/build.ninja; ninja builds there on the Linux file system; check_imports.sh
# (N1) checks every binary that changed; the binaries are then copied to build/out/<config>/ on NTFS (Windows runs
# them natively there, design 7.1), skipping files whose bytes did not change. All of that is ninja edges (configure.py). meok-stub.exe (cli/stub.c, the
# console forwarder that the installer and the portable zip ship as meok-cli.exe, decision 0017) is built every time since WP-3.2; --stub is accepted and
# does nothing more.
# Exit status: 0 only if the compile had no warning, the import check passed and the copy succeeded.
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(dirname "$SCRIPT_DIR")
CFG=release; STUB=0
for a in "$@"; do
  case "$a" in
    debug|release) CFG=$a ;;
    --stub) STUB=1 ;;
    *) echo "usage: tools/build.sh [debug|release] [--stub]" >&2; exit 1 ;;
  esac
done
[ "$(id -u)" -ne 0 ] || { echo "build: refusing to run as root (uid 0)" >&2; exit 1; }
TC=${MEOK_TOOLCHAIN:-$HOME/.local/share/meok-toolchain}
[ -f "$TC/env.sh" ] || { echo "build: toolchain not found at $TC; run tools/bootstrap.sh" >&2; exit 1; }
# shellcheck disable=SC1091
. "$TC/env.sh"
command -v ninja >/dev/null 2>&1 || { echo "build: ninja not on PATH after sourcing $TC/env.sh" >&2; exit 1; }

t0=$EPOCHREALTIME
eval "$(python3 -I "$SCRIPT_DIR/configure.py" "$CFG")"      # builddir, outdir, epoch, changed
export SOURCE_DATE_EPOCH=$epoch                              # 7.6: from the VERSION file's date

targets=(Meok.exe meok-cli.exe meokdev.dll meok-devhost.exe lockhold.exe fakeviewer.exe meok-stub.exe)    # fakeviewer.exe: the stand-in for SumatraPDF of WP-4.1; lockhold.exe: the test helper of WP-2.4 (holds a file open as another process would); meok-stub.exe: the forwarder (WP-3.2)
want=(); for t in "${targets[@]}"; do want+=("$outdir/$t"); done

# ninja links, runs check_imports.sh (N1) on each changed binary, and only then copies it to build/out/<config>/.
log=$(mktemp "${MEOK_CACHE:-$HOME/.cache/meok}/build.XXXXXX.log")
trap 'rm -f "$log"' EXIT
if ! ninja -C "$builddir" "${want[@]}" >"$log" 2>&1; then cat "$log" >&2; echo "build: FAILED (compile, link, import check or copy; see above)" >&2; exit 1; fi
sed "s|$outdir/||" "$log" | grep -v -E '^ninja: (Entering|no work)' || true
if grep -q 'warning:' "$log"; then echo "build: FAILED, the compiler printed warnings (see above)" >&2; exit 1; fi
# C112 (WP-3.6): the install edge is `restat`, so ninja trusts a build/out file whose recorded time is current, whatever its bytes (seen after a build from a second
# cache directory: "OK in 282 ms" and the old exes still in build/out). When ninja found nothing to do, compare the bytes of every product with the link output and
# replace a stale one (about 0.5 s on this PC, so it is not done after a build that had work: B20's edit-compile-link loop pays nothing for it).
if grep -q '^ninja: no work to do' "$log"; then
  mkdir -p "$outdir"
  for t in "${targets[@]}"; do
    if ! cmp -s "$builddir/$t" "$outdir/$t"; then
      cp -f "$builddir/$t" "$outdir/$t"
      echo "build: $t in build/out was stale (its bytes differed from the link output): replaced"
    fi
  done
fi
for t in "${targets[@]}"; do cat "$builddir/$t.imports"; done | sed "s|$builddir/||"
t1=$EPOCHREALTIME
printf 'build %s OK in %d ms\n' "$CFG" $(( (${t1/./} - ${t0/./}) / 1000 ))
