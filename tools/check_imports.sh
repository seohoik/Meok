#!/usr/bin/env bash
# N1 / T-BLD-01: Meok must contain no network capability.
#
#   tools/check_imports.sh FILE...        exit 0 if every file passes, 1 if any fails, 2 on a usage or tool error
#   tools/check_imports.sh --self-test    builds deliberately bad (and one good) binaries in a scratch directory and
#                                         checks that this script rejects the bad ones and accepts the good one
#
# A file fails if
#   1. its import table or delay-load table names a DLL that is not on the allow-list below (network DLLs are named as
#      such in the message), or
#   2. it contains the name of a network DLL as a string (ASCII or UTF-16LE), which would mean a run-time LoadLibrary.
# To allow a new system DLL, add it to ALLOW below in the same commit that needs it (the diff is the review).
# WP-4.9 (R14): tools/package.sh and T-PKG-05 also run it on the installer, uninstall.exe and the NSIS plug-ins (extracted with the toolchain's 7-Zip).
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
TC=${MEOK_TOOLCHAIN:-$HOME/.local/share/meok-toolchain}
CACHE=${MEOK_CACHE:-$HOME/.cache/meok}
# shellcheck disable=SC1091
[ -f "$TC/env.sh" ] && . "$TC/env.sh"
command -v llvm-readobj >/dev/null 2>&1 || { echo "check_imports: llvm-readobj not found (run tools/bootstrap.sh)" >&2; exit 2; }

# Lower-case DLL names the product may import (design 7.4 LIBS, plus the UCRT forwarders api-ms-win-crt-*).
ALLOW=" kernel32.dll user32.dll gdi32.dll comctl32.dll comdlg32.dll shell32.dll shlwapi.dll imm32.dll ole32.dll
 dwmapi.dll uxtheme.dll msimg32.dll advapi32.dll psapi.dll bcrypt.dll "
ALLOW=" $(printf '%s' "$ALLOW" | tr -s ' \n' '  ') "          # WP-4.9 (R14): the list is written over two lines; the newline after ole32.dll made "ole32.dll " never match, so the NSIS outputs failed on a checker bug
# Stems of network DLLs, used for the message and for the string scan (WP-4.9: webservices, the Windows web-services API, and cryptnet, which fetches certificate revocation lists, added).
NET="wininet winhttp ws2_32 wsock32 mswsock urlmon dnsapi iphlpapi netapi32 wldap32 httpapi rasapi32 wlanapi winsock webservices cryptnet"

is_allowed() {
  case "$1" in
    api-ms-win-crt-*.dll) return 0 ;;
  esac
  case "$ALLOW" in *" $1 "*) return 0 ;; esac
  return 1
}

check_file() {
  local f=$1 bad=0 dll low stem
  [ -f "$f" ] || { echo "FAIL $f: no such file"; return 1; }
  # `Import {` and `DelayImport {` blocks both print "Name: x.dll".
  local dlls dump
  dump=$(llvm-readobj --coff-imports "$f" 2>&1) || { echo "FAIL $f: llvm-readobj could not read it: $(printf '%s' "$dump" | head -n 1)"; return 1; }
  dlls=$(printf '%s\n' "$dump" | sed -n 's/^ *Name: \(.*\.[dD][lL][lL]\) *$/\1/p' | sort -u)
  if [ -z "$dlls" ]; then echo "FAIL $f: no import table found (not a PE file?)"; return 1; fi
  while IFS= read -r dll; do
    low=$(printf '%s' "$dll" | tr 'A-Z' 'a-z')
    is_allowed "$low" && continue
    stem=${low%.dll}
    if printf ' %s ' "$NET" | grep -q " $stem "; then echo "FAIL $f: imports network DLL $dll"
    else echo "FAIL $f: imports $dll, which is not on the allow-list in tools/check_imports.sh"; fi
    bad=1
  done <<< "$dlls"
  # String scan for run-time loads: network DLL names as ASCII or UTF-16LE text anywhere in the file.
  local hit
  while IFS= read -r hit; do echo "FAIL $f: contains the string '${hit#* }' (${hit%% *})"; bad=1; done < <(
    python3 -I -c 'import sys
d = open(sys.argv[1], "rb").read().lower()
for n in sys.argv[2:]:
    if n.encode() in d: print("ASCII", n)
    if n.encode("utf-16le") in d: print("UTF-16", n)' "$f" $NET)
  if [ "$bad" -eq 0 ]; then
    echo "PASS $f: imports $(printf '%s\n' "$dlls" | wc -l | tr -d ' ') DLLs, all on the allow-list; no network DLL name inside"
    return 0
  fi
  return 1
}

if [ "${1:-}" = "--self-test" ]; then
  CC=x86_64-w64-mingw32-clang
  work=$(mktemp -d "$CACHE/check_imports.XXXXXX") || { echo "check_imports: cannot create a scratch directory under $CACHE" >&2; exit 2; }
  trap 'rm -rf "$work"' EXIT
  build() { # name, source, extra link flags
    printf '%s\n' "$2" > "$work/$1.c"
    "$CC" -O1 -o "$work/$1.exe" "$work/$1.c" ${3:-} >/dev/null 2>"$work/$1.log" || { echo "check_imports: building $1 failed"; cat "$work/$1.log"; exit 2; }
  }
  build good   '#include <windows.h>
int main(void) { return (int)GetTickCount() & 1; }'
  build ws2    '#include <winsock2.h>
int main(void) { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d); }' -lws2_32
  build wininet '#include <windows.h>
#include <wininet.h>
int main(void) { return InternetOpenW(L"x", 0, NULL, NULL, 0) != NULL; }' -lwininet
  build dynamic '#include <windows.h>
int main(void) { return LoadLibraryW(L"winhttp.dll") != NULL; }'
  build other  '#include <windows.h>
int main(void) { return (int)GetFileVersionInfoSizeW(L"x", NULL); }' -lversion
  build ole    '#include <windows.h>
#include <objbase.h>
int main(void) { return (int)CoInitializeEx(NULL, 0); }' -lole32
  fails=0
  expect() { # name, want (0 pass, 1 fail)
    local out rc
    set +e; out=$(check_file "$work/$1.exe"); rc=$?; set -e
    printf '%s\n' "$out" | sed "s|$work/||"
    if [ "$rc" -ne "$2" ]; then echo "SELF-TEST WRONG: $1 should exit $2 but exited $rc"; fails=1; fi
  }
  expect good 0
  expect ws2 1
  expect wininet 1
  expect dynamic 1
  expect other 1
  expect ole 0                                                    # the regression test of R14: ole32.dll is on the allow-list (the NSIS stub imports it) and must pass
  # the two stems added by WP-4.9, as run-time strings (the import libraries of a Windows SDK are not needed): webservices and cryptnet
  build ws_string '#include <windows.h>
int main(void) { return LoadLibraryW(L"webservices.dll") != NULL; }'
  build cn_string '#include <windows.h>
int main(void) { return LoadLibraryW(L"cryptnet.dll") != NULL; }'
  expect ws_string 1
  expect cn_string 1
  if [ "$fails" -eq 0 ]; then echo "self-test OK: the good binaries passed (also ole32); the six bad binaries (ws2_32 import, wininet import, run-time winhttp, webservices and cryptnet strings, off-list import) were rejected"; exit 0; fi
  exit 1
fi

[ "$#" -ge 1 ] || { echo "usage: tools/check_imports.sh FILE... | --self-test" >&2; exit 2; }
rc=0
for f in "$@"; do check_file "$f" || rc=1; done
exit "$rc"
