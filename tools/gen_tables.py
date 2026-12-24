#!/usr/bin/env python3
"""gen_tables.py: turns the Korean name data (core/data/ko_*.txt) into the C tables that are compiled into Meok (design 5.3.3, WP-1.5).

    python3 tools/gen_tables.py            write core/src/mk_pii_name_tables.c
    python3 tools/gen_tables.py --check    exit 1 when the committed C file is not what the data files produce (no file is written)

No data file is read at run time. The output is deterministic (no date, sorted tables), so the committed file can be compared byte for
byte; configure.py does not run this script, so after editing a data file run it and commit the C file together with the data.
Python 3 standard library only.
"""
from __future__ import annotations

import hashlib
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "core" / "data"
OUT = ROOT / "core" / "src" / "mk_pii_name_tables.c"
FILES = ["ko_surnames.txt", "ko_surname_latin.txt", "ko_given_syllables.txt", "ko_name_labels.txt", "ko_name_suffix.txt", "ko_name_stop.txt", "ko_name_nonperson.txt"]
HON, TITLE, PART, VERB, NOUN, PLACE = 1, 2, 4, 8, 16, 32  # keep in step with MK_NM_* in core/src/mk_pii_name.h
S0, NS = 0xAC00, 11172
MAX_STOP, MAX_TAIL, MAX_CLOSER = 8, 6, 8


def die(msg: str):
    print(f"gen_tables: {msg}", file=sys.stderr)
    sys.exit(2)


def lines(name: str):
    """(section, tokens) of every data line; '#' starts a comment; [x] switches the section."""
    sec = ""
    for n, raw in enumerate((DATA / name).read_text(encoding="utf-8").splitlines(), 1):
        t = raw.split("#", 1)[0].strip()
        if not t:
            continue
        if t.startswith("[") and t.endswith("]"):
            sec = t[1:-1]
            continue
        yield sec, t.split(), f"{name}:{n}"


def syl(ch: str, where: str) -> int:
    if len(ch) != 1 or not (S0 <= ord(ch) < S0 + NS):
        die(f"{where}: {ch!r} is not one Hangul syllable")
    return ord(ch) - S0


def seq(word: str, where: str, limit: int) -> list[int]:
    if not word or len(word) > limit:
        die(f"{where}: {word!r} is empty or longer than {limit} syllables")
    return [syl(c, where) for c in word]


def bits(members: set[int]) -> list[int]:
    b = [0] * ((NS + 7) // 8)
    for m in members:
        b[m >> 3] |= 1 << (m & 7)
    return b


def cstr(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def build() -> str:
    o: list[str] = []
    w = o.append
    digests = [f"{f} sha256 {hashlib.sha256((DATA / f).read_bytes()).hexdigest()}" for f in FILES]

    # ---- surnames ----
    single: set[int] = set()
    compound: set[tuple[int, int]] = set()
    for sec, toks, where in lines("ko_surnames.txt"):
        for t in toks:
            if sec == "single":
                single.add(syl(t, where))
            elif sec == "compound":
                if len(t) != 2:
                    die(f"{where}: a compound surname has two syllables: {t!r}")
                compound.add((syl(t[0], where), syl(t[1], where)))
            else:
                die(f"{where}: entry outside [single] and [compound]")
    # ---- surname spellings ----
    srom: dict[int, list[str]] = {}
    crom: dict[tuple[int, int], list[str]] = {}
    for _, toks, where in lines("ko_surname_latin.txt"):
        word, vs = toks[0], toks[1:]
        if not vs or any(not v.isascii() or not v.islower() for v in vs):
            die(f"{where}: spellings must be lower-case ASCII, at least one")
        if len(word) == 1:
            srom[syl(word, where)] = vs
        elif len(word) == 2:
            crom[(syl(word[0], where), syl(word[1], where))] = vs
        else:
            die(f"{where}: surname {word!r}")
    for s in single:
        if s not in srom:
            die(f"ko_surname_latin.txt has no line for the surname {chr(S0 + s)}")
    for c in compound:
        if c not in crom:
            die(f"ko_surname_latin.txt has no line for the surname {chr(S0 + c[0])}{chr(S0 + c[1])}")
    # ---- given syllables ----
    given: dict[int, list[str]] = {}
    for _, toks, where in lines("ko_given_syllables.txt"):
        s = syl(toks[0], where)
        if s in given:
            die(f"{where}: {toks[0]} twice")
        if any(not v.isascii() or not v.islower() for v in toks[1:]):
            die(f"{where}: spellings must be lower-case ASCII")
        given[s] = toks[1:]
    # ---- labels ----
    labels: list[tuple[str, list[int]]] = []
    quals: list[tuple[str, list[int]]] = []   # WP-2.3c: the words that may follow a person label ("신청인 정보:"); the section [qualifier] of ko_name_labels.txt
    for sec, toks, where in lines("ko_name_labels.txt"):
        if sec not in ("", "qualifier"):
            die(f"{where}: section [{sec}] is not known (only [qualifier])")
        # one label per line; the words of a line are joined ("보내는 사람"), and spaces inside a label are ignored when matching
        text = " ".join(toks)
        cps = [ord(c.lower()) for c in text if c != " "]
        if not cps or len(cps) > 16:
            die(f"{where}: label length")
        (quals if sec == "qualifier" else labels).append((text, cps))
    labels.sort(key=lambda x: (-len(x[1]), x[0]))
    quals.sort(key=lambda x: (-len(x[1]), x[0]))
    # ---- suffixes, closings, particles ----
    tails: dict[tuple[int, ...], int] = {}
    closers: dict[tuple[int, ...], int] = {}
    cls_of = {"honorific": HON, "title": TITLE, "particle": PART, "verbal": VERB, "noun": NOUN, "place": PLACE}
    for sec, toks, where in lines("ko_name_suffix.txt"):
        if sec not in cls_of:
            die(f"{where}: entry outside [honorific], [title], [particle], [verbal] and [noun]")
        for t in toks:
            if t.startswith("("):
                key = tuple(ord(c) for c in t)
                if len(key) > MAX_CLOSER:
                    die(f"{where}: closing mark too long")
                closers[key] = closers.get(key, 0) | cls_of[sec]
            else:
                key = tuple(seq(t, where, MAX_TAIL))
                tails[key] = tails.get(key, 0) | cls_of[sec]
    # ---- stop list: "기준*" is an open stem (WP-2.3): it also stops when a noun-forming suffix follows (기준일) ----
    stopset: set[tuple[int, ...]] = set()
    opens: dict[tuple[int, ...], int] = {}     # 1: a noun-forming suffix may follow ("기준*"), 2: a place suffix may follow (WP-2.3c rework: "수원+" stops 수원시, 강남구), 3: an agreement entry (1.1: "조세~")
    for _, toks, where in lines("ko_name_stop.txt"):
        for t in toks:
            if t.endswith("~"):     # 1.1: a noun of two syllables that ends in a vowel: the matcher does not let it stop a word when 은 이 을 과 follows it, alone or before what may follow a name
                key = tuple(seq(t[:-1], where, MAX_STOP))
                if len(key) != 2 or key[1] % 28 != 0:
                    die(f"{where}: {t!r}: an agreement entry has two syllables and ends in a vowel")
                stopset.add(key)
                opens[key] = 3
                continue
            key = tuple(seq(t.rstrip("*+"), where, MAX_STOP))
            stopset.add(key)
            if t.endswith("*"):
                opens[key] = 1
            elif t.endswith("+"):
                opens[key] = 2
    # ---- WP-2.3c rework: the words that are no person where a name is read from its place (a number after it, a role above it); the same form as the stop list ----
    npset: set[tuple[int, ...]] = set()
    npopen: dict[tuple[int, ...], int] = {}
    for _, toks, where in lines("ko_name_nonperson.txt"):
        for t in toks:
            key = tuple(seq(t.rstrip("*+"), where, MAX_STOP))
            if len(key) < 2:
                die(f"{where}: {t!r} has one syllable")
            npset.add(key)
            if t.endswith("*"):
                npopen[key] = 1
            elif t.endswith("+"):
                npopen[key] = 2
    # a title of two or more syllables is also a label that may stand before a name (위원장 한상철, 운용역 X): weak, as every label followed by a space alone (WP-2.3)
    have = {text.replace(" ", "") for text, _ in labels}
    for k, c in sorted(tails.items()):
        text = "".join(chr(S0 + x) for x in k)
        if c & TITLE and len(k) >= 2 and text not in have:
            labels.append((text, [ord(ch) for ch in text]))
    labels.sort(key=lambda x: (-len(x[1]), x[0]))
    for text, _ in labels + quals:  # a label is a word that introduces a name, never a name (예금주, 위임인): every Hangul label without a space is stopped; so is a qualifier (한글 in "성명(한글)")
        if all(S0 <= ord(c) < S0 + NS for c in text) and 2 <= len(text) <= MAX_STOP:
            stopset.add(tuple(ord(c) - S0 for c in text))
    for k, c in tails.items():  # a title or honorific of two or more syllables is a word, never a name (부장, 선생님)
        if c & (HON | TITLE) and len(k) >= 2:
            stopset.add(k)
    stops = sorted(stopset)

    w("/* mk_pii_name_tables.c: the Korean name tables of the name layers (design 5.3.3, WP-1.5).")
    w(" * GENERATED by tools/gen_tables.py from core/data/ko_*.txt. DO NOT EDIT BY HAND.")
    w(" * Regenerate after a change of a data file:  python3 tools/gen_tables.py     Verify that this file is current:  python3 tools/gen_tables.py --check")
    w(" * configure.py does not run the generator, so this file is committed with the data. Nothing here is read from disk at run time.")
    w(" * Inputs:")
    for d in digests:
        w(f" *   {d}")
    w(" * Syllables are stored as indexes from U+AC00 (0 to 11171). */")
    w('#include "mk_pii_name.h"')
    w("")
    for nm, ms in (("mk_nm_surname_bits", single), ("mk_nm_given_bits", set(given))):
        w(f"const uint8_t {nm}[MK_NM_BITS] = {{")
        b = bits(ms)
        for i in range(0, len(b), 24):
            w("    " + ", ".join(str(x) for x in b[i:i + 24]) + ",")
        w("};")
        w("")
    cl = sorted(compound)
    w(f"const uint16_t mk_nm_compound[{len(cl)}][2] = {{ " + ", ".join(f"{{ {a}, {b} }}" for a, b in cl) + " };")
    w(f"const int mk_nm_n_compound = {len(cl)};")
    w("")
    tl = sorted(tails.items(), key=lambda kv: (-len(kv[0]), kv[0]))
    w(f"const mk_nm_tail mk_nm_tails[{len(tl)}] = {{")
    for k, c in tl:
        w(f"    {{ {len(k)}, {c}, {{ " + ", ".join(str(x) for x in k) + " } },  /* " + "".join(chr(S0 + x) for x in k) + " */")
    w("};")
    w(f"const int mk_nm_n_tails = {len(tl)};")
    w("")
    cc = sorted(closers.items())
    w(f"const mk_nm_closer mk_nm_closers[{len(cc)}] = {{")
    for k, c in cc:
        w(f"    {{ {len(k)}, {c}, {{ " + ", ".join(f"0x{x:X}" for x in k) + " } },  /* " + "".join(chr(x) for x in k) + " */")
    w("};")
    w(f"const int mk_nm_n_closers = {len(cc)};")
    w("")
    w(f"const mk_nm_stop mk_nm_stops[{len(stops)}] = {{")
    for k in stops:
        w(f"    {{ {len(k)}, {opens.get(k, 0)}, {{ " + ", ".join(str(x) for x in k) + " } },  /* " + "".join(chr(S0 + x) for x in k) + (" agreement" if opens.get(k) == 3 else " open" if k in opens else "") + " */")
    w("};")
    w(f"const int mk_nm_n_stops = {len(stops)};")
    w("")
    nps = sorted(npset)
    w(f"const mk_nm_stop mk_nm_nonperson[{len(nps)}] = {{")
    for k in nps:
        w(f"    {{ {len(k)}, {npopen.get(k, 0)}, {{ " + ", ".join(str(x) for x in k) + " } },  /* " + "".join(chr(S0 + x) for x in k) + (" open" if k in npopen else "") + " */")
    w("};")
    w(f"const int mk_nm_n_nonperson = {len(nps)};")
    w("")
    for i, (text, cps) in enumerate(labels):
        w(f"static const uint32_t lab{i}[] = {{ " + ", ".join(f"0x{c:X}" for c in cps) + " };")
    w(f"const mk_nm_label mk_nm_labels[{len(labels)}] = {{")
    for i, (text, cps) in enumerate(labels):
        w(f"    {{ {cstr(text)}, lab{i}, {len(cps)}, {1 if cps[0] < 128 else 0} }},")
    w("};")
    w(f"const int mk_nm_n_labels = {len(labels)};")
    w("")
    for i, (text, cps) in enumerate(quals):
        w(f"static const uint32_t qual{i}[] = {{ " + ", ".join(f"0x{c:X}" for c in cps) + " };")
    w(f"const mk_nm_label mk_nm_quals[{len(quals)}] = {{")
    for i, (text, cps) in enumerate(quals):
        w(f"    {{ {cstr(text)}, qual{i}, {len(cps)}, 0 }},")
    w("};")
    w(f"const int mk_nm_n_quals = {len(quals)};")
    w("")
    w(f"const mk_nm_rom mk_nm_surname_rom[{len(srom)}] = {{")
    for k in sorted(srom):
        w(f"    {{ {k}, {cstr(' '.join(srom[k]))} }},  /* {chr(S0 + k)} */")
    w("};")
    w(f"const int mk_nm_n_surname_rom = {len(srom)};")
    w("")
    w(f"const mk_nm_rom2 mk_nm_compound_rom[{len(crom)}] = {{")
    for k in sorted(crom):
        w(f"    {{ {k[0]}, {k[1]}, {cstr(' '.join(crom[k]))} }},  /* {chr(S0 + k[0])}{chr(S0 + k[1])} */")
    w("};")
    w(f"const int mk_nm_n_compound_rom = {len(crom)};")
    w("")
    gv = sorted((k, v) for k, v in given.items() if v)
    w(f"const mk_nm_rom mk_nm_given_rom[{len(gv)}] = {{")
    for k, v in gv:
        w(f"    {{ {k}, {cstr(' '.join(v))} }},  /* {chr(S0 + k)} */")
    w("};")
    w(f"const int mk_nm_n_given_rom = {len(gv)};")
    w("")
    return "\n".join(o)


def main() -> int:
    text = build()
    if "--check" in sys.argv[1:]:
        have = OUT.read_text(encoding="utf-8") if OUT.exists() else None
        if have != text:
            print("gen_tables: core/src/mk_pii_name_tables.c is not current; run python3 tools/gen_tables.py", file=sys.stderr)
            return 1
        print("gen_tables: mk_pii_name_tables.c is current")
        return 0
    OUT.write_text(text, encoding="utf-8", newline="\n")
    print(f"gen_tables: wrote {OUT.relative_to(ROOT)} ({len(text.splitlines())} lines)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
