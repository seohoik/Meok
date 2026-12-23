# Changes

## 1.0.3 (2026-12-23)

This version corrects four faults that left private data behind on the computer or in the file. A damaged or hostile PDF no longer blocks the window, and nothing is left out any more without a message.

### If you used "Open without history" or cleared an author with an earlier version

- **Look in the backup folder** (`%LOCALAPPDATA%\Meok\backup`, or `data\backup` beside a portable Meok.exe). It can hold copies of files that you opened without history. They are deleted after 7 days unless you changed that; Tools > Settings > Backup > "Empty now" deletes every copy at once, those of your other files included.
- Such files can also be in the list of recent documents, if they had a password, or if you saved them from the page organiser. Remove them there with Delete.
- **An author, title, subject or keywords that you cleared or changed in the properties can still be in the file.** Open the file again with this version. A field that you had cleared is shown again if the file still holds it: clear it and save. A field that you had changed has to be changed once more.

### Private data

- A file that is opened without history no longer leaves a copy in the backup folder when it is saved. The first-save notice and the status bar say so: there is then no earlier version to go back to.
- It stays private when it is read again, opened with its password, or saved from the page organiser. Until now it could then appear among the recent documents, and a recovery copy of unsaved changes was kept.
- Windows is asked not to list such a file among its own recent files when it is chosen or saved in a file dialog.
- After a redaction, Meok says when the backup folder still holds earlier copies of the file, which contain what was removed, and offers to delete them. It never deletes them by itself: they may be the last copies of the original.
- Changing or clearing the title, author, subject or keywords in the properties now also changes the second place where a PDF states them (its XMP metadata). An author that stands only there is shown and can be cleared. The rest of that data stays, the statement that a file is PDF/A included; data that cannot be read is removed.

### Damaged and hostile files

- A page that takes very long to draw no longer blocks the window. Other pages, commands and saving go on, the status bar says that the page is slow, and the window can be closed or another file opened after two seconds at most, or fifteen while a change is still being made. A save that is under way is finished first.
- The same holds for bookmarks, page labels, thumbnails, fonts and forms that are built to take for ever. A search says how many pages it could not read, and the list of comments says when it could not read the text under a mark.
- An error inside the PDF engine that used to end the program now ends only the step that met it. Changes that are not saved yet stay.
- Files with a very large shared list of resources are read much faster, and damaged bookmarks no longer make a file count as changed just by opening it.

### Nothing left out without a message

- When memory ran out while a redaction was prepared, a mark could be left out silently. The redaction now stops with a message, before anything is changed.
- `meok-cli text --pages` and `pages --rotate` cut long lists short: of 51 page numbers 23 were read, of 100 rotations 44 were made. `annots --occurrence all` stopped after 64 places. They now do all of it, or refuse a list that is too long.
- The page organiser takes up to 16 files at once. Of a larger number it took the first ones; now it takes none and says so.
- Very large pages, such as plans, are drawn at every zoom. Above 1 GB for one picture they stayed white.
- Thumbnails far from the current page stay visible.

### Installing an update

- **The installer now notices that Meok is running.** It asks you to close it; a silent installation (`/S`) changes nothing and ends with exit code 3. Until now a silent installation left the old program in place and reported success, and an uninstallation left the program behind.
- An installation over an earlier one keeps your choices for the right-click entry and the desktop icon.

### Known limits

- The copies in the backup folder are matched by file name. A file of the same name from another folder is counted and deleted with them, and copies made under another name are not found.
- Windows and other programs, such as a PDF viewer that Meok hands a file to, may keep records of their own.
- Deleting a file does not wipe the disk.

### 한국어 요약

- **이전 판에서는 "기록 없이 열기"로 연 파일도 저장하면 백업 폴더에 사본이 남았습니다.** `%LOCALAPPDATA%\Meok\backup` 폴더를 확인하세요(휴대용은 Meok.exe 옆 `data\backup`). 7일이 지나면 지워지고, 도구 > 설정 > 백업의 [지금 비우기]는 다른 파일의 백업까지 모두 지웁니다.
- 기록 없이 연 파일이 다시 읽기, 암호 입력, 쪽 정리의 저장 뒤에 최근 문서와 복구본에 남던 문제를 고쳤습니다. 최근 문서에 남은 항목은 Delete로 빼세요.
- 가리기 전에 저장해 둔 이전 백업이 남아 있으면 검증 결과 창에서 알리고, 지울지 고를 수 있습니다. 저절로 지우지는 않습니다. 원본의 마지막 사본일 수 있기 때문입니다.
- **문서 정보에서 지운 작성자 이름이 파일 안의 다른 자리(XMP)에 남던 문제를 고쳤습니다.** 이전 판에서 지운 파일을 이 판으로 다시 열면 남아 있는 이름이 보입니다. 한 번 더 지우고 저장하세요.
- **손상되었거나 일부러 무겁게 만든 PDF가 창을 멈추지 못합니다.** 그리는 데 오래 걸리는 쪽이 있어도 다른 쪽을 보고, 저장하고, 닫을 수 있습니다. 엔진 오류가 나도 프로그램이 꺼지지 않습니다.
- 말없이 빠지던 것을 고쳤습니다. 명령줄의 긴 쪽 목록, 64곳이 넘는 표시, 쪽 정리에서 한 번에 16개가 넘는 파일은 이제 모두 처리하거나 거절하고 알립니다.
- 설치 프로그램이 실행 중인 Meok을 알아봅니다. 닫아 달라고 묻고, 저절로 닫지는 않습니다. 덮어 설치해도 오른쪽 클릭 메뉴와 바탕 화면 아이콘 선택은 그대로입니다.
- 백업은 파일 이름으로 찾습니다. 다른 폴더에 있던 같은 이름의 파일도 함께 세고 함께 지웁니다.

## 1.0.2 (2026-12-22)

This version corrects faults of 1.0.0 and 1.0.1 in redaction and in the editing of text. It adds no feature.

### If you redacted files with 1.0.0 or 1.0.1

**Search the redacted files again with this version. If it lists a telephone or resident number, redact that file again from the original.** Where the characters of a number stand more than about 0.15 em further apart than usual (2 points at a size of 12), or each in a box of its own, both versions could leave the number in the file and still report a pass. The second search of 1.0.1 missed most of them as well.

### Editing the text of a page

- **1.0.0 and 1.0.1 could put the wrong characters on the page.** In a PDF that LibreOffice made, and in others whose fonts use codes of their own, a changed number or word could be drawn as other characters, while the text that is copied from the page was right. Look again at the pages you edited in such files. Meok now uses the font inside the document only for characters that it is seen to show correctly, and another font for the rest.
- Text can be changed to a longer or shorter one in PDFs printed from Chrome. Such changes used to be cancelled.
- A line whose digits and letters use different fonts is edited as one piece, and each character keeps the font of its kind.
- Bold that was made by outlining the letters stays bold in text that is changed or moved.
- Letters no longer run into each other when a font with other letter widths has to stand in for one that is not installed.
- When a font is not installed, more substitutes are tried before the change is refused.

### Redaction

- Telephone numbers with wide letter spacing are found: evenly spaced, unevenly spaced near the limit (`01 0-23 45-6789`), and with one digit to a box. The same holds for resident numbers, which were missed with uneven spacing, in boxes, and where another number with wide spacing stood on the same row. The second search of the saved file looks for them too.
- Rows of single digits that only look like such a number are left out, or listed without a tick where they could be one.
- A mobile number after a figure that could be an area code (`02 010-2345-6789`) is found as a whole. It used to be listed without its last four digits and without a tick.
- Headings that were made bold by outlining no longer become heavier on a page where something is redacted.
- The labels that Chrome puts on spaces are kept, except those whose text was removed or cannot be told apart from it.

### Known limits

- Text is edited one line at a time. A paragraph does not wrap again when a line becomes longer.
- A search word that you type is not found where wide letter spacing separates its digits or Latin letters. Redaction then stops with an error and saves nothing. Korean words are found.

### 한국어 요약

- **1.0.0과 1.0.1은 자간이 넓은 전화번호와 주민등록번호를 놓치고도 검증을 통과했다고 알릴 수 있었습니다.** 글자 사이가 벌어진 번호나 한 칸에 한 자씩 적힌 번호가 그렇습니다. 이미 가린 파일을 이 버전으로 다시 검색해 보고, 번호가 나오면 원본에서 다시 가리세요.
- 앞에 `02` 같은 숫자가 붙은 휴대폰 번호(`02 010-2345-6789`)도 온전히 찾습니다.
- **1.0.0과 1.0.1은 LibreOffice로 만든 PDF 등에서 고친 숫자나 글자를 화면에 다른 글자로 그릴 수 있었습니다.** 복사한 글자는 맞게 나와 알아채기 어렵습니다. 그런 파일에서 글자를 고쳤다면 그 쪽을 다시 확인하세요.
- Chrome에서 인쇄한 PDF에서도 글자 길이가 달라지는 고치기가 됩니다.
- 숫자와 한글의 글꼴이 다른 줄도 한 번에 고칠 수 있습니다.
- 외곽선으로 굵게 만든 제목이 가림이나 고치기 뒤에 더 굵어지지 않습니다.
- 글자는 한 줄씩 고칩니다. 줄이 길어져도 문단이 다시 나뉘지는 않습니다.

## 1.0.1 (2026-12-22)

This version corrects faults of 1.0.0. The one addition is a second search of a file after it has been redacted.

### If you redacted files with 1.0.0

**Redact them again from the original with 1.0.1, and look again at files you have already shared.** 1.0.0 could report a pass and still leave text in the file:

- the value of a form field whose box had been marked,
- the text of a deleted comment that had a reply, and the subject and formatted text of any comment,
- a second bookmark or comment that held the same value as the first,
- everything after the 256th piece of one large selection,
- digits that a changed mask setting should have removed,
- after "Later" at the recovery question: a recovery copy on this computer that still held what a redaction over the original had removed.

It also missed numbers: resident numbers that break at a line end, that stand after a company's number in the same row, or that use a space, full stop, slash or similar in place of the hyphen; and telephone numbers such as `010)1234-5678` and `010-34567890`. Confirmed names after the 256th, and a name that was typed while a search was running, were not searched for.

### Redaction

- The saved file is searched a second time with looser rules. Something that looks like a number and was not in the list turns the result amber. This search covers numbers, not names or pages that are only pictures.
- Pages that are scans or mostly pictures are named as not read, also when the picture has margins or is as small as an identity card.
- Changing the mask searches again, and ticks that were set by hand are kept.
- `redact --from-scan` refuses a scan result that belongs to another file. `--strict` counts the warnings of the search. `--auto` and `--pii` report low-confidence items that were left in the file.
- Long documents with many marks are much faster: 1,250 marks on 50 pages took 27 s to apply and now take 0.1 s.

### Your work and your files

- The original is no longer overwritten when a redaction or Save As finishes while the page organiser holds unsaved changes, or when Ctrl+S is pressed while a redaction is being applied.
- Opening another file, closing or quitting during a redaction asks first. Until the redacted file is written, nothing can be marked, changed, undone or saved.
- A recovery copy that was put off with "Later" is kept, and is asked about again.
- When Windows shuts down, a recovery copy of unsaved changes is written at once. Page changes in the organiser have no recovery copy: Windows is asked to wait for them.
- The page organiser stays open until its save has succeeded or failed. A dialog that is closed while it works no longer leaves a change that the window does not know of.
- A page that already had an error when the file was opened no longer blocks every save.
- After a refused save, undo works again.

### Stability

- No more crash on closing a page after an annotation on it was changed.
- Bookmarks that point back at themselves no longer hang a merge, a split, a page operation or a search.

### Known limits

- Names, and text inside pictures, can still be missed. Read the result before you share it.
- A resident number that is split over two table cells without a hyphen is not recognised.
- Saving a document of several thousand pages takes longer than in 1.0.0, because the file is now written from a second copy.
- As in 1.0.0, a page that is put together from around a hundred parts which all share one resource list can keep a search or a redaction from finishing. Nothing is written in that case.

### 한국어 요약

- **1.0.0으로 가린 파일은 원본을 1.0.1로 다시 가리세요. 이미 공유한 파일도 확인하세요.** 1.0.0은 검증을 통과하고도 양식 값, 댓글, 같은 값이 든 두 번째 책갈피 등을 파일에 남길 수 있었고, 줄이 바뀌거나 띄어 쓴 번호를 놓칠 수 있었습니다.
- 저장한 파일을 느슨한 규칙으로 한 번 더 찾아, 의심되는 번호가 남으면 노란색으로 알립니다. 이름은 이 검색에 들어가지 않습니다.
- 가림 적용 중의 Ctrl+S나 쪽 정리 중의 저장이 원본을 덮어쓰던 문제를 고쳤습니다.
- 가림이나 저장이 끝나기 전에 닫으려 하면 먼저 묻고, "나중에"를 고른 복구본은 그대로 둡니다. Windows가 종료될 때는 저장하지 않은 변경을 복구본으로 남깁니다.
- 주석을 고친 뒤 닫을 때 멈추던 문제와, 잘못된 책갈피 때문에 응답이 없던 문제를 고쳤습니다.

## 1.0.0 (2026-12-18)

First public version.
