#!/usr/bin/env bash
# Meok toolchain bootstrap (design 7.2). User-level, idempotent, no sudo, refuses to run as root.
#
# Installs, from downloads verified against tools/toolchain.lock:
#   llvm-mingw (UCRT, Linux host)            -> $TC/llvm-mingw
#   micromamba (static)                      -> $TC/bin/micromamba
#   GNU make + ninja (conda-forge, private)  -> $TC/prefix
#   NSIS portable (makensis.exe)             -> $TC/nsis
# and downloads the MuPDF source tarball into the cache (tools/build_mupdf.sh unpacks it).
# Then installs the test oracles pdfminer.six and pikepdf into the user site and reports the result.
#
# Re-running does nothing when the stamps match the lock. Options:
#   --verify   report only: re-hash every cached download against the lock and check each tool starts; exit 1 on any failure
# Environment overrides: MEOK_TOOLCHAIN (default ~/.local/share/meok-toolchain),
#                        MEOK_CACHE (default ~/.cache/meok).
set -euo pipefail
umask 022

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
LOCK=${MEOK_LOCK:-$SCRIPT_DIR/toolchain.lock}
TC=${MEOK_TOOLCHAIN:-$HOME/.local/share/meok-toolchain}
CACHE=${MEOK_CACHE:-$HOME/.cache/meok}
DL=$CACHE/dl
STAMPS=$TC/.stamps
VERIFY=0
CHANGED=0

say() { printf '%s\n' "$*"; }
die() { printf 'bootstrap: ERROR: %s\n' "$*" >&2; exit 1; }

[ "$(id -u)" -ne 0 ] || die "refusing to run as root (uid 0); run as your normal user"
[ "${1:-}" != "--verify" ] || VERIFY=1
[ -f "$LOCK" ] || die "lock file not found: $LOCK"
for t in curl tar xz sha256sum python3 awk; do
  command -v "$t" >/dev/null 2>&1 || die "required host tool missing: $t"
done

if [ "$VERIFY" = 1 ]; then
  bad=0
  while read -r key sha file _; do
    p=$DL/$file
    if [ ! -f "$p" ]; then say "absent  $key (not cached; fine if the tool is installed)"; continue; fi
    got=$(sha256sum "$p" | awk '{print $1}')
    if [ "$got" = "$sha" ]; then say "OK      $key"; else say "MISMATCH $key: expected $sha got $got"; bad=1; fi
  done < <(awk '$1 !~ /^#/ && NF >= 4 { print $1, $2, $3 }' "$LOCK")
  for t in "$TC/llvm-mingw/bin/x86_64-w64-mingw32-clang" "$TC/prefix/bin/make" "$TC/prefix/bin/ninja" "$TC/bin/micromamba"; do
    if "$t" --version >/dev/null 2>&1; then say "runs    $t"; else say "FAILS   $t"; bad=1; fi
  done
  [ -f "$TC/nsis/makensis.exe" ] && say "present $TC/nsis/makensis.exe" || { say "MISSING $TC/nsis/makensis.exe"; bad=1; }
  exit "$bad"
fi
mkdir -p "$TC/bin" "$STAMPS" "$DL"

lock_get() { # key column -> value
  awk -v k="$1" -v c="$2" '$1 !~ /^#/ && $1 == k { print $c; exit }' "$LOCK"
}
sha_of() { sha256sum "$1" | awk '{print $1}'; }
stamp_ok() { # key -> 0 if stamp equals lock sha
  [ -f "$STAMPS/$1" ] && [ "$(cat "$STAMPS/$1")" = "$(lock_get "$1" 2)" ]
}
stamp_set() { lock_get "$1" 2 > "$STAMPS/$1"; }

DEST=
fetch() { # key -> sets DEST to the verified local file; downloads only when absent or hash-bad
  local key=$1 sha file url got
  sha=$(lock_get "$key" 2); file=$(lock_get "$key" 3); url=$(lock_get "$key" 4)
  [ -n "$sha" ] && [ -n "$file" ] && [ -n "$url" ] || die "lock entry incomplete for $key"
  DEST=$DL/$file
  if [ -f "$DEST" ]; then
    got=$(sha_of "$DEST")
    if [ "$got" = "$sha" ]; then return 0; fi
    say "  cached $file fails its SHA-256 (got $got); discarding"
    rm -f "$DEST"
  fi
  say "  downloading $file"
  rm -f "$DEST.part"
  curl -fL --retry 3 --connect-timeout 30 --silent --show-error -o "$DEST.part" "$url" \
    || { rm -f "$DEST.part"; die "download failed: $url"; }
  got=$(sha_of "$DEST.part")
  if [ "$got" != "$sha" ]; then
    rm -f "$DEST.part"
    die "SHA-256 mismatch for $file
  expected $sha
  actual   $got
  url      $url
(not installed; if the upstream file legitimately changed, review it and update tools/toolchain.lock)"
  fi
  mv "$DEST.part" "$DEST"
  CHANGED=1
}

# ---------------------------------------------------------------- llvm-mingw
say "[1/6] llvm-mingw"
if stamp_ok llvm-mingw && [ -x "$TC/llvm-mingw/bin/x86_64-w64-mingw32-clang" ]; then
  say "  ok: installed, hash matches lock"
else
  fetch llvm-mingw
  say "  unpacking"
  rm -rf "$TC/llvm-mingw.tmp" "$TC/llvm-mingw"; mkdir -p "$TC/llvm-mingw.tmp"
  tar -xJf "$DEST" -C "$TC/llvm-mingw.tmp" --strip-components=1
  mv "$TC/llvm-mingw.tmp" "$TC/llvm-mingw"
  stamp_set llvm-mingw; CHANGED=1
fi

# ---------------------------------------------------------------- micromamba
say "[2/6] micromamba"
if stamp_ok micromamba && [ -x "$TC/bin/micromamba" ]; then
  say "  ok: installed, hash matches lock"
else
  fetch micromamba
  say "  extracting bin/micromamba (no bzip2 binary needed; python tarfile)"
  python3 -I - "$DEST" "$TC/bin/micromamba.tmp" <<'PY'
import sys, tarfile
src, dst = sys.argv[1], sys.argv[2]
with tarfile.open(src, "r:bz2") as t:
    data = t.extractfile("bin/micromamba").read()
with open(dst, "wb") as f:
    f.write(data)
PY
  chmod 755 "$TC/bin/micromamba.tmp"; mv "$TC/bin/micromamba.tmp" "$TC/bin/micromamba"
  stamp_set micromamba; CHANGED=1
fi

# ---------------------------------------------------------------- make + ninja (conda-forge)
say "[3/6] make and ninja (private conda prefix)"
CONDA_KEYS=$(awk '$1 ~ /^conda:/ { print $1 }' "$LOCK")
CONDA_FP=$(for k in $CONDA_KEYS; do printf '%s %s\n' "$k" "$(lock_get "$k" 2)"; done | sha256sum | awk '{print $1}')
if [ -f "$STAMPS/conda-set" ] && [ "$(cat "$STAMPS/conda-set")" = "$CONDA_FP" ] \
   && [ -x "$TC/prefix/bin/make" ] && [ -x "$TC/prefix/bin/ninja" ]; then
  say "  ok: installed, hashes match lock"
else
  FILES=()
  for k in $CONDA_KEYS; do fetch "$k"; FILES+=("$DEST"); done
  say "  installing ${#FILES[@]} verified packages with micromamba (offline, explicit files, no solver)"
  rm -rf "$TC/prefix"
  MAMBA_ROOT_PREFIX="$TC/mamba-root" "$TC/bin/micromamba" create -y -q --no-rc --offline \
    -p "$TC/prefix" "${FILES[@]}" >/dev/null
  [ -x "$TC/prefix/bin/make" ] && [ -x "$TC/prefix/bin/ninja" ] || die "conda install did not produce make and ninja"
  printf '%s\n' "$CONDA_FP" > "$STAMPS/conda-set"; CHANGED=1
fi

# ---------------------------------------------------------------- NSIS
say "[4/6] NSIS portable"
if stamp_ok nsis && [ -f "$TC/nsis/makensis.exe" ]; then
  say "  ok: installed, hash matches lock"
else
  fetch nsis
  say "  unpacking (python zipfile; exes get the execute bit so WSL interop can start them)"
  rm -rf "$TC/nsis.tmp" "$TC/nsis"; mkdir -p "$TC/nsis.tmp"
  python3 -I - "$DEST" "$TC/nsis.tmp" <<'PY'
import os, sys, zipfile
src, dst = sys.argv[1], os.path.realpath(sys.argv[2])
with zipfile.ZipFile(src) as z:
    for info in z.infolist():
        parts = info.filename.split("/")[1:]          # strip the top directory nsis-3.11/
        if not parts or not parts[-1]:
            continue
        if ".." in parts:
            raise SystemExit("unsafe path in zip: " + info.filename)
        out = os.path.join(dst, *parts)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with z.open(info) as s, open(out, "wb") as f:
            f.write(s.read())
        if out.lower().endswith((".exe", ".dll")):
            os.chmod(out, 0o755)
PY
  [ -f "$TC/nsis.tmp/makensis.exe" ] || die "makensis.exe not found in the NSIS archive"
  mv "$TC/nsis.tmp" "$TC/nsis"
  stamp_set nsis; CHANGED=1
fi

# ---------------------------------------------------------------- 7-Zip (WP-4.1)
say "[4b/6] 7-Zip (the tests read the files inside the installer with it; its own prefix, so that make and ninja are never touched)"
if stamp_ok sevenzip && [ -x "$TC/prefix-7z/bin/7zz" ]; then
  say "  ok: installed, hash matches lock"
else
  FILES=()
  for k in sevenzip conda:libgcc conda:libstdcxx conda:_openmp_mutex conda:libgomp; do fetch "$k"; FILES+=("$DEST"); done
  rm -rf "$TC/prefix-7z"
  MAMBA_ROOT_PREFIX="$TC/mamba-root-7z" "$TC/bin/micromamba" create -y -q --no-rc --offline -p "$TC/prefix-7z" "${FILES[@]}" >/dev/null
  [ -x "$TC/prefix-7z/bin/7zz" ] || die "conda install did not produce 7zz"
  stamp_set sevenzip; CHANGED=1
fi

# ---------------------------------------------------------------- MuPDF source tarball
say "[5/6] MuPDF source tarball (download and verify only; tools/build_mupdf.sh unpacks it)"
if stamp_ok mupdf-src && [ -f "$DL/$(lock_get mupdf-src 3)" ]; then
  say "  ok: cached, hash matches lock"
else
  fetch mupdf-src; stamp_set mupdf-src
fi

# ---------------------------------------------------------------- env file for the other scripts
ENVF=$TC/env.sh
NEWENV=$(printf '# generated by tools/bootstrap.sh; source it to put the Meok toolchain on PATH\nexport MEOK_TOOLCHAIN=%q\nexport PATH=%q:%q:$PATH\n' \
  "$TC" "$TC/llvm-mingw/bin" "$TC/prefix/bin")
if [ ! -f "$ENVF" ] || [ "$(cat "$ENVF")" != "$NEWENV" ]; then printf '%s\n' "$NEWENV" > "$ENVF"; CHANGED=1; fi

# ---------------------------------------------------------------- test oracles (pip, user level)
say "[6/6] test oracles (pdfminer.six, pikepdf; pip --user)"
ORACLE_FAIL=0
pkg_version() { (cd / && python3 -c 'import importlib.metadata as m,sys; print(m.version(sys.argv[1]))' "$1" 2>/dev/null) || true; }
for pkg in pdfminer.six pikepdf; do
  v=$(pkg_version "$pkg")
  if [ -n "$v" ]; then say "  ok: $pkg $v already installed"; continue; fi
  say "  installing $pkg"
  log=$( (cd / && python3 -m pip install --user --quiet --disable-pip-version-check "$pkg") 2>&1 ) && rc=0 || rc=$?
  if [ "$rc" -ne 0 ] && printf '%s' "$log" | grep -q 'externally-managed-environment'; then
    say "  pip refused (PEP 668); retrying with --break-system-packages for this oracle package only"
    log=$( (cd / && python3 -m pip install --user --quiet --disable-pip-version-check --break-system-packages "$pkg") 2>&1 ) && rc=0 || rc=$?
  fi
  v=$(pkg_version "$pkg")
  if [ "$rc" -eq 0 ] && [ -n "$v" ]; then
    say "  installed: $pkg $v"; CHANGED=1
  else
    ORACLE_FAIL=1
    say "  FAILED: $pkg (the tests fall back to PyMuPDF plus the built-in raw-stream scan). Last pip lines:"
    printf '%s\n' "$log" | tail -n 4 | sed 's/^/    /'
  fi
done

# ---------------------------------------------------------------- report
say ""
say "== Versions =="
( . "$ENVF"
  printf 'clang      : %s\n' "$(x86_64-w64-mingw32-clang --version | sed -n 1p)"
  printf 'llvm-ar    : %s\n' "$(llvm-ar --version | sed -n '/LLVM version/{s/^ *//;p;}')"
  printf 'make       : %s\n' "$(make --version | sed -n 1p)"
  printf 'ninja      : %s\n' "$(ninja --version)"
  printf 'micromamba : %s\n' "$("$TC/bin/micromamba" --version)"
  # makensis.exe is deliberately not launched: through WSL interop a launch from the Linux FS is slow,
  # so the version comes from the pinned archive name. Run it from build/out/ when needed.
  printf 'makensis   : NSIS %s (portable zip, makensis.exe present; not launched here)\n' "$(lock_get nsis 3 | sed 's/^nsis-//; s/\.zip$//')"
)
printf 'pdfminer.six: %s\n' "$(pkg_version pdfminer.six | sed 's/^$/UNAVAILABLE/')"
printf 'pikepdf     : %s\n' "$(pkg_version pikepdf | sed 's/^$/UNAVAILABLE/')"
say ""
say "== Pinned downloads (SHA-256 from tools/toolchain.lock; each verified before use) =="
awk '$1 !~ /^#/ && NF >= 4 { printf "%-22s %s  %s\n", $1, $2, $3 }' "$LOCK"
say ""
if [ "$CHANGED" = 0 ]; then
  say "bootstrap: nothing to do (all hashes match the lock)"
else
  say "bootstrap: done"
fi
[ "$ORACLE_FAIL" = 0 ] || say "bootstrap: WARNING: a test-oracle package is unavailable (see step 6); the toolchain itself is complete"
exit 0
