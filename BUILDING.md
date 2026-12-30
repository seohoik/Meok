# Building Meok 1.2.0 from this source

This repository is the Corresponding Source of `Meok.exe` and `meok-cli.exe` (GNU AGPL 3 or later; the texts are in the `LICENSES` folder of the release). It holds Meok's own
source, the build scripts, and the patches to MuPDF. The MuPDF 1.28.7 source archive is downloaded by `tools/bootstrap.sh`, which checks its SHA-256. The build runs on Linux (WSL is fine) and cross-compiles
for 64-bit Windows with llvm-mingw. Nothing is installed with administrator rights.

## What is where

- `app/`, `core/`, `cli/`: the program (C11, and one C++17 file, `core/src/mk_tess.cpp`, between Meok and Tesseract). `core/data/`: the word lists that `tools/gen_tables.py` compiles into `core/src/mk_pii_name_tables.c`.
- `tools/`: `bootstrap.sh` (toolchain), `build_mupdf.sh` (MuPDF), `configure.py` and `build.sh` (Meok), `check_imports.sh`, `package.sh` and `mkdist.py` (release), `toolchain.lock` (every download and its SHA-256).
- `docs/design.md`: threads, hostile files, limits and updates in short.
- `installer/`: the NSIS script `meok.nsi` and `licenses.json`, the list of licence texts that go into the release.
- `LICENSES/`: the licence texts and notices of the release (the same files as in the installer and the portable zip), with `NOTICE.txt` and `MuPDF-modifications.txt`.
- `third_party/patches/`: the patches to MuPDF.
- `third_party/tessdata/`: the trained data of the text recognition, with its origin and what was changed.
- `VERSION`: the version and the date (the date is the time stamp of every file in the release).

## The pinned toolchain (`tools/toolchain.lock`)

- llvm-mingw 20261215, UCRT, Linux host: `llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz`, SHA-256 `7f4e94c4c3a22644d55d161c15c3c0cb4aae2373a83af87e460bb8c0af7058be`, https://github.com/mstorsjo/llvm-mingw/releases/download/20261215/llvm-mingw-20261215-ucrt-ubuntu-22.04-x86_64.tar.xz
- micromamba (to unpack GNU make 4.4.1 and ninja 1.13.2 from conda-forge into a private prefix): `micromamba-2.10.0-0.tar.bz2`, SHA-256 `9a97976244929bbae28fb1fae504e74a3e7e6d1932870e3a03321f01b7fbd07b`
- NSIS 3.11 (its `makensis.exe` is run through the Windows interoperability of WSL): `nsis-3.11.zip`, SHA-256 `c7d27f780ddb6cffb4730138cd1591e841f4b7edb155856901cdf5f214394fa1`, https://sourceforge.net/projects/nsis/files/NSIS%203/3.11/nsis-3.11.zip/download
- MuPDF 1.28.7: `mupdf-1.28.7-source.tar.gz`, SHA-256 `4052527c5064dc15033f8c2d842665afd409be520c9f52945ef703e5dec9d3ea`, https://mupdf.com/downloads/archive/mupdf-1.28.7-source.tar.gz

`tools/bootstrap.sh` downloads each file only when it is not already in `~/.cache/meok/dl/` and refuses a file whose SHA-256 differs from the lock. To build without the network, copy
`mupdf-1.28.7-source.tar.gz` into `~/.cache/meok/dl/` first; the other files are the toolchain's own downloads.

## The patches to MuPDF

`tools/build_mupdf.sh` unpacks the tarball (after checking its SHA-256) into `~/.cache/meok/src/mupdf-1.28.7` and applies, in name order, with `patch -p1`:

1. `third_party/patches/0001-filter-text-gap-after-removed-glyph.patch`
2. `third_party/patches/0002-sanitize-hook-at-removed-text.patch`
3. `third_party/patches/0003-stroke-state-of-stroked-text.patch`
4. `third_party/patches/0004-tesseract-header-and-errors.patch`
5. `third_party/patches/0005-undo-record-of-nested-operations.patch`
6. `third_party/patches/0006-redact-by-the-middle-of-a-character.patch`
7. `third_party/patches/0007-equal-objects-by-checksum.patch`
8. `third_party/patches/0008-page-table-and-page-order.patch`
9. `third_party/patches/0009-mark-without-recursion.patch`
10. `third_party/patches/0010-local-objects-and-room-for-new-ones.patch`
11. `third_party/patches/0011-widths-of-an-added-font.patch`

## Commands

```
tools/bootstrap.sh                                   # toolchain, once
MEOK_XCFLAGS_EXTRA="-mguard=cf" MEOK_OUT_TAG=-cfg tools/build_mupdf.sh release   # MuPDF, with Control Flow Guard (about a minute)
tools/build.sh release                               # Meok.exe, meok-cli.exe, meok-stub.exe (the installed meok-cli.exe), the development host
tools/package.sh                                     # builds twice in clean caches, compares, writes dist/ with SHA256SUMS
```

`tools/package.sh` builds the release twice, each time from a clean cache with MuPDF compiled from the tarball, and refuses to write `dist/` unless every file of the two builds has the same SHA-256.

## Tests

GitHub runs all of them on Windows for every push (`.github/workflows/test.yml`). By hand, on Windows, after `tools/build.sh release`:

| Command (`python3 ...`) | What it checks |
|---|---|
| `tests/units.py --exe build/out/release/meok-devhost.exe` | The unit suites that are built into `meokdev.dll` (`core/src/mk_test_*.c`) |
| `tests/regress/t_redact_cli.py --exe build/out/release/meok-cli.exe` | What `redact` answers about pages it could not read and about a scan result of another file; two names that begin alike, in titles and bookmarks |
| `tests/regress/t_redact_places.py --exe build/out/release/meok-cli.exe` | Bookmarks, comments, the copies of a form value, a list of 300 names, numbers with wide letter spacing, low-confidence finds and the second search of the saved file (V11) |
| `tests/regress/t_redact_neighbours.py --exe build/out/release/meok-cli.exe` | What a redaction leaves alone (the lines above and below, the next letter, longer words) and that the check after it does not refuse a sound result; the time for 7,200 numbers |
| `tests/regress/t_pages.py --exe build/out/release/meok-cli.exe` | What page work leaves behind and takes along: nothing of a removed page stays in the file, whatever led to it; comments and layers of added pages; the old text of a comment; words of the PDF format as text to be removed; a long list of bookmarks, and the time for long files |
| `tests/regress/t_text_edit.py --exe build/out/release/meok-cli.exe` | Text replaced in lines with labels on their spaces, with two fonts, with fonts that have codes of their own and with outlined letters; a redaction beside them takes out the labels of removed text only |
| `tests/regress/t_redact_ui.py --exe build/out/release/Meok.exe` | The review panel and the "verified" line of the window: marks that follow the text through edits, page work, undo and redo, names and marks without a limit, results that name failures first, the page organiser, and the time for 30,000 marks |
| `tests/regress/t_saved_as.py --exe build/out/release/Meok.exe` | A save under another name leaves the original file as it was |
| `tests/regress/t_data_safety.py --exe build/out/release/Meok.exe` | Opening, closing, marking and saving while a redaction, a dialog or the page organiser is still at work, a recovery copy that is put off, the end of the Windows session, text that is still being typed, changes that are still under way and a list of recent files that cannot be read: no unsaved work is lost and no original is overwritten |
| `tests/regress/t_privacy.py --exe build/out/release/Meok.exe` | What stays behind: a file that was opened without history leaves nothing in the profile folder, copies from before a redaction are named and deleted only on request, and a cleared author is gone from the whole file |
| `tests/regress/t_hostile.py --exe build/out/release/Meok.exe` | Damaged and hostile files: a page, a list of bookmarks or a form that would take hours does not hold up the window, leaving a slow page and OK while a preview is drawn do not wait, unsaved work is not lost, and the command line answers |
| `tests/regress/t_limits.py --exe build/out/release/Meok.exe` | Long lists, a page of 3 m by 3 m, thumbnails far from the current page and many files at once are done whole or refused, never cut short without a word. Pages of different sizes, thousands of comments, the bitmaps of a large zoom, long labels, a hidden toolbar and a change of the screen scaling |
| `tests/regress/t_index.py --exe build/out/release/meok-cli.exe` | The index of the folder search: it finds what Ctrl+F finds, knows a resident number without holding it, follows files that change, move or go, names every file that it could not read, and survives a program that is killed while it writes |
| `tests/regress/t_folder_search.py --exe build/out/release/Meok.exe` | The window "Find in folders": words, folders, scans and keys, files that change while it is open, a hit that is opened, a damaged index, and a saved document that is read again |
| `tests/regress/t_scans.py --exe build/out/release/Meok.exe` | Scanned pages (made-up ones, in `tests/regress/data`) are read, what is found in them is redacted, and the result is read once more; the window reads the whole document at one press, is stopped, and is used meanwhile. With `--only windows_reader`: what Windows' own Korean recognition reads, where it is installed (`.github/workflows/windows-ocr.yml` installs it) |

On Linux, add `--runner wine`. The tests of fonts need the Windows fonts, Gulim and Batang included (on a Windows that is not Korean: the optional feature "Korean Supplemental Fonts").

`tests/update_check.py --setup NEW.exe --old OLD.exe --programs FOLDER` checks the installer as an update: while Meok runs it changes nothing and ends with exit code 3, afterwards it replaces the programs and
keeps the user's choices. It is for a test machine too.

`tests/install_check.py --dir FOLDER` checks the files of a release: checksums, install, install over itself, uninstall, and that the user's files stay. It is for a test machine: it refuses to start where Meok is
installed. `.github/workflows/release.yml` runs it when a release is published.

## Publishing a release

1. Set the version and the date in `VERSION`, give `CHANGELOG.md` the same heading, and change the other places that name the version (`python3 tools/release_notes.py --check` lists what is missing).
2. Bring the commit to `main` and wait until the workflow "Test" has passed.
3. On GitHub: Actions > Publish release > Run workflow.

The workflow (`.github/workflows/publish.yml`) builds the files with `tools/package.sh`, installs, updates and removes them on Windows, creates the tag and the release page with the section of `CHANGELOG.md`, and
checks the published files once more. It stops for a version that is published already, for another branch than `main`, and for a commit whose tests have not passed. Only its last step can write to the repository.

## The Windows Package Manager (winget)

`python3 tools/winget.py` writes the files that offer a published release to winget, into `build/winget`. Meok itself stays offline; with these files in Microsoft's list, `winget upgrade` finds a new version when the
user asks for updates. Each version needs its own pull request to `microsoft/winget-pkgs`, made after the release is published. The test workflow checks the files with `winget validate`.
