# Design notes

What the source does not say in one place. Each file starts with a comment on its own part.

## Processes and threads

- Every window is a process of its own. A second document is opened by starting `Meok.exe` again, so a fault in one document cannot take another one with it.
- The window thread never calls MuPDF on a document. One thread, the doc thread (`app/src/docthread.c`), owns the open document. Work reaches it through a queue, and results come back as window messages.
- `meok-cli.exe` and the window use the same core (`core/`). The core knows nothing of windows.
- What is being typed belongs to the document. Before a save, a close, another file or the exit, `frame_edits_first()` puts the open text into the document and waits for changes that are still on their way to the doc thread,
  three seconds at most. Only then does `annot_confirm_discard()` ask. When the engine refuses the change, the request is dropped and the text is open again.
- The list of comments is read in slices of 40 ms (`dt_scan()`), after the page on the screen, the text and the search. A save reads it whole, because the numbers of the objects change with it.
- Bitmaps are given away by their distance from the view, those of another zoom first (`cache_trim()`).

## Files that hold up or break the engine

A PDF can ask for hours of drawing in a few hundred bytes, and MuPDF ends the program when nothing catches one of its errors. There are three layers against this (1.0.3):

1. **Work can be stopped.** Everything that only reads a document runs with MuPDF's cookie. It is stopped when nobody wants the result any more (another page, another file, the window closes), when background work keeps
   something waiting that the person looks at (it is done again later), and when background work goes on for too long (it is given up). The limits are at the top of `docthread.c`. Work that changes or saves a document is
   never stopped halfway.
   A job that changes the document and then reads it, such as the list of comments, says so with `dt_job_reads()` before each page; from there on it can be stopped, and only the page that takes too long is given up.
   A job that nobody waits for (the recovery copy, the text under the pointer) interrupts the page on the screen only after 20 seconds, and then less and less often, so that the page is drawn in the end.
2. **An error costs the job, not the program.** `mk_guarded()` (`core/src/mk_session.c`) catches an engine error that nothing else caught. The job reports a failure, and a change that was
   half done is taken back (`mk_after_cutoff()`).
3. **The window can leave.** One path, one shading or one text operator is a single step for MuPDF and does not look at the cookie. When the person opens another file while such a step runs, the window hands that file
   to a new Meok and ends. The document that is given up has no unsaved work: with unsaved work the question about it comes first.

The command line has layer 2 only. It has no time limit, because a script that starts it can set one.

A separate process for the engine was the alternative. It was left out for the window, because the window is a process of its own already, and checking each file in a second process first would slow down every opening.
Work on many files at once, such as a search in folders, is different: one bad file must not end the whole run, so that belongs in worker processes with a limit on time and memory.

## Scanned pages

- `core/src/mk_ocr.c` decides which pages are read, draws them, hands them to several threads and keeps the results. `mk_ocr_read.c` turns one picture into words: it takes red ink off, turns the page upright and
  levels it, and reads it line by line. `mk_ocr_lines.c` finds the lines. `mk_tess.cpp` is the only file that talks to Tesseract, and `mk_ocr_win.c` to Windows' own recogniser, where there is one.
- A page has several readings: the built-in engine without the red ink, the lines that red ink touches once more with it, smaller sizes for large print, and Windows'. They are never merged into one "best" text. Every search looks at each
  reading by itself, and what any of them finds is listed: for a redaction, a second opinion that is wrong costs a tick, and one that is left out costs a person's number.
- `mk_pii_read.c` looks for numbers that a reading got nearly right. These rules run on text from pictures only; in typed text they would raise false alarms.
- After a redaction the marked pictures are read again (check V10 in `mk_verify.c`), because a line is often read better when its neighbour is gone. What turns up there is marked and the file is saved once more.
  Text that was read is searched by the rule of that check, in which spaces and dashes count for nothing (`MK_FIND_LOOSE`): a machine puts them where it sees gaps.
- Nothing that was read is written into the document.
- A page that was read never counts as safe. The warning about it stays, whatever the checks say. The one exception is a typed page whose pictures show nothing at all, such as a coloured band.

## What a redaction takes, and what its check looks for

- A character goes when its middle is under a mark. Its box is no measure: it reaches from the descender to the ascender of the font, higher than any letter, and where lines are close together it lies partly in the
  line above and the line below. MuPDF removes what such a box touches, and took the neighbours of a mark away with it, without a sign. `third_party/patches/0006` changes that, `snap_chars()` in `mk_redact.c` widens a mark
  that is drawn by hand by the same rule, and checks V1 and V5 judge by it.
- The check of the saved file looks for every string that was removed. Of a resident registration number whose front stays, that is the back half: the digit after the dash and the six that are gone. It counts where it stands
  by itself or ends the whole number, because in a long list the same digits are somebody else's date of birth.
- The letters of a name inside a longer word (a company that has it in its own name) are listed, but not ticked. They are then left by choice, and the check knows it.
- A mark is a place on the page and the text that is under it (`core/src/mk_under.c`). After every change of a page the marks on it are looked for again by their text; one that is not found loses its tick, and the window says
  so. Nothing is ever removed at a place that was found before the last change.
- What the check has to look for belongs to a step of the undo history: undo takes it back, redo brings it again, and work on pages or lines before the save is followed. What a later redaction marks is no longer left by
  choice (`mk_verify_plan_unkeep()`).
- A word can be a word of the PDF format as well (`Page`, `Font`). The check passes over it only where it stands wholly as a name that the format defines, and never where a document puts names of its own
  (`core/src/mk_verify_names.c`).
- The name of a person can also be the name of the designer in an embedded font. It is taken out of the font's own table.
- A list may hold thousands of numbers. No step of a redaction or of its check compares each with each; `tests/regress/t_redact_neighbours.py` watches the time.

## What a removed page leaves behind

A page is removed by taking it out of the page tree; the save then leaves out every object that nothing refers to. One reference that stays, behind a button or in a list of pictures that all pages share, keeps the whole page in
the file. `core/src/mk_pages_gone.c` repairs the places that the format defines, takes the entries out of shared lists that only removed pages used, and at last walks over everything that can still be reached and cuts what leads
to a removed page, wherever it is. If that walk cannot be finished, the change is refused. An extract and a split go the same way.

## The folder search

"Find in folders" (`app/src/search_win.c`, `core/src/mk_index*.c`) looks for words in every PDF file below the folders that were chosen.

- **Why an index of our own.** A full-text database keeps its word lists as plain text, so everything in every document would lie readable in one file. Meok's index is encrypted with a key that Windows keeps for the user account (DPAPI), and is opened piece by piece. It holds the text as Ctrl+F sees it, compressed, and for each file a small signature that says which files cannot hold a word; only the others are looked into. 3,000 documents are searched in 0.03 to 0.2 seconds.
- **What it does not hold.** The last six digits of a resident registration number are never stored. In their place stands a fingerprint made with the key, so a whole number that is typed is still found. Nothing beyond the seventh digit can be looked for in part.
- **Reading.** PDF files are read in processes of their own (`index worker`), several at a time, with limits on time and memory, so a file that breaks the engine costs one worker and is listed as not read. A file is read again when its size or time has changed. A file that moved is recognised and not read again.
- **What could not be searched is part of the answer.** Scans without text, files with a password, files that are only in the cloud, damaged files and pages, and folders that could not be opened are counted beside the results and listed with the reason. Files in the cloud are not downloaded.
- **Several programs.** One program writes at a time (`index\lock`); any number may look meanwhile. The catalogue is only ever added to, so a program that is killed loses the file it was writing and nothing else.
- **No service.** While the window is open Windows reports changes in the folders, and an update follows after some quiet. Nothing runs when it is closed, with one exception: after Meok itself has saved a PDF, a second Meok without a window reads that one file again (`mk_set_saved_hook`), so that what was just redacted cannot be found any more.
- **What a person looks for stays off the command line**, because Windows can log command lines. The words travel to the document window in its environment, or in the message to a window that is open already.

## Nothing is cut short without a word

A limit is allowed. Reaching it is an error or a notice, and never a shorter result that looks complete. When memory runs out for one mark of a redaction, the whole redaction stops before it changes anything.

## Updates

Meok has no network code and does not look for updates (`tools/check_imports.sh` checks that no network library is linked). Updates come through the Windows Package Manager; `tools/winget.py` writes the files for it.
The installer therefore has to work without a window: it changes nothing while Meok runs and ends with exit code 3, it never closes Meok, and it keeps the choices of the installation before it.
