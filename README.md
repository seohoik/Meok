# Meok

A lightweight Windows PDF editor built on the open-source [MuPDF](https://mupdf.com) engine, made for my own day-to-day office work.

Meok is a single native program (C11 and Win32, no runtime to install). It works offline: it has no telemetry and no update check, and it links no Windows network library. The interface is in Korean or English.

## What it does

- **Edit and annotate:** change the original text of a page; highlight, underline, strike out, text boxes, notes, rectangles and image stamps.
- **Find and redact personal data:** names, Korean resident registration numbers (주민등록번호) and phone numbers, in text and in scanned pages. A built-in reader turns the scans of a whole document into searchable text, on your own computer. Every match is listed for review before anything is removed. The redacted copy is then checked, and it is not saved if the check fails.
- **Find in folders:** words, numbers and phrases in every PDF of the folders or drives you choose, in a fraction of a second. The index stays on your computer, encrypted. Scanned pages can be read for it too.
- **Remember files:** recent documents, pinned files, and the page where you stopped.
- **Organise pages:** add, delete, move and insert pages from other PDFs or pictures.
- **Stamp:** watermarks, headers and footers, page numbers and Bates numbers.
- **Office tools:** reduce file size, set or remove a password, and open the current page from SumatraPDF with Ctrl+E.

## Please check redacted files yourself

Redaction is a tool, not a guarantee. Read the result before you share it.

- **Look at every scanned page yourself.** Handwriting and text that is faint, very small or under a stamp can be missed when a scan is read.
- Names, and pages whose hidden text differs from what is drawn, can hide data that the search misses. Mark such places by hand.
- Numbers of passports, bank cards and accounts, e-mail addresses and postal addresses are not searched for.
- A number that is split between visible and invisible text on the same line is not recognised.
- The program comes without any warranty (see the licence).

[CHANGELOG.md](CHANGELOG.md) lists what changed in each version. **Read it first if you redacted files with 1.0.0 or 1.0.1, or if you opened files without history or cleared an author with any version before 1.1.0.**

## Build

The build runs on Linux (WSL is fine) and cross-compiles for 64-bit Windows 10 or later.

```
tools/bootstrap.sh
MEOK_XCFLAGS_EXTRA="-mguard=cf" MEOK_OUT_TAG=-cfg tools/build_mupdf.sh release
tools/build.sh release
```

`tools/bootstrap.sh` downloads the pinned toolchain and the MuPDF 1.28.7 source archive and checks each against its SHA-256. The binaries go to `build/out/release/`. [BUILDING.md](BUILDING.md) has the details.

Every push is built and tested on Windows by GitHub; [BUILDING.md](BUILDING.md#tests) lists the tests.

This repository is an export of the program's source. Of the tests, only the module tests (`core/src/mk_test_*.c`) and the scripts under `tests/` are part of it, and the working notes are not, so comments that mention a work package (`WP-…`), a decision or a file under `docs/` or `tests/` may point to something that is not here.

## 한국어 안내

Meok(먹)은 PDF의 글자를 고치고, 주석을 달고, 개인정보(이름, 주민등록번호, 전화번호)를 찾아 지우고, 스캔한 문서도 읽어서 찾고, 쪽을 정리하고, 워터마크를 넣는 가벼운 Windows 프로그램입니다. 인터넷을 쓰지 않습니다. 사용법은 [빠른 안내](docs/release/README-ko.txt)에, 단축키는 [단축키 표](docs/release/shortcuts-ko.txt)에 있습니다. 가림 결과는 공유하기 전에 꼭 눈으로 확인하세요. 스캔한 쪽은 특히 그렇습니다.

## Licence and credits

Meok is free software under the [GNU Affero General Public License, version 3](LICENSE) or later.

It is built on **MuPDF**, Copyright (C) 2006-2026 Artifex Software, Inc., used under the same licence with a few small patches (`third_party/patches/`). Scanned pages are read by **Tesseract** with **Leptonica**, from the same source archive, and with trained data for Hangul from the Tesseract project (`third_party/tessdata/`). The program also contains FreeType, lcms2, OpenJPEG, libjpeg, zlib, jbig2dec and others. [THIRD-PARTY.md](THIRD-PARTY.md) lists every component and its licence. Meok is not affiliated with Artifex or with SumatraPDF.
