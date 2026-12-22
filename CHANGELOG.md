# Changes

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
