# Changes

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
