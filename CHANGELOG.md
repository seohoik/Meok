# Changes

## 1.2.0 (2026-12-30)

Meok now searches whole folders and drives: type a few words, and it lists every PDF that holds them, with the pages.

### Find in folders

- **Edit > Find in folders (Ctrl+Alt+F)**, or the button on the home screen, opens a window of its own. Add the folders or drives once. Meok reads the PDF files in them, and from then on an answer comes while you type.
- All the words that you type have to be in the document. Words that belong together go between quotation marks. Spaces, dashes and full-width characters make no difference, as with Ctrl+F.
- Each document is listed with the pages where the words stand and the line around them. Open one, and Ctrl+F is already set to the same words, on the page that you chose.
- Names of files are searched as well.
- New, changed, moved and deleted files are noticed while the window is open, and when it is opened again. After you save a file in Meok, that file is read again at once, so that what you have just redacted in it cannot be found in it any more. The original that you kept is still found.
- **What could not be searched is said beside the results and listed with the reason**: scans, files with a password, damaged files, files that are only in the cloud, and folders that could not be opened.
- Scanned pages are read when you ask for it with "Read scanned pages too" for a folder. That takes several seconds for each page and happens in the background.
- The command line has the same: `meok-cli index add`, `index update`, `index search`, `index status`, `index remove`, `index clear`.

### What is kept, and where

- What was read is kept in `%LOCALAPPDATA%\Meok\index`, or in `data\index` beside a portable Meok.exe, encrypted for your Windows account. Another account cannot read it.
- The last six digits of resident numbers are never kept. A whole number that you type is still found, but not a part of it that goes beyond the seventh digit.
- "Delete the index" in the window removes it. The documents themselves are never touched. An uninstallation removes the index as well.
- Nothing runs in the background when the window is closed, except for the file that you have just saved.

### Known limits

- The words are searched in the text that a PDF holds. A picture inside a typed page is read only with "Read scanned pages too".
- What reading a scan missed, such as handwriting, is not found. Finding nothing is no proof that a word stands nowhere.
- The search finds documents. It does not redact them: open each one for that.

### 한국어 요약

- **폴더나 드라이브에 있는 모든 PDF에서 한 번에 찾습니다.** 편집 > 폴더에서 찾기(Ctrl+Alt+F)에서 폴더를 한 번 고르면, 그 아래의 PDF를 미리 읽어 두었다가 치는 대로 문서와 쪽을 보여 줍니다. Enter를 누르면 그 쪽이 열리고 같은 낱말이 표시됩니다.
- 여러 낱말을 쓰면 모두 든 문서를 찾고, "따옴표"로 묶으면 그 말 그대로 찾습니다. 파일 이름도 찾습니다.
- 바뀐 파일은 저절로 다시 읽습니다. Meok에서 저장한 파일은 바로 다시 읽으므로, 방금 가린 내용은 그 파일에서 더 나오지 않습니다. 남겨 둔 원본에서는 계속 나옵니다.
- **찾아보지 못한 문서는 이유와 함께 보여 줍니다.** 스캔한 문서, 암호가 걸린 파일, 손상된 파일, 클라우드에만 있는 파일입니다. 스캔한 쪽은 폴더마다 "스캔한 쪽도 읽기"를 켜면 읽습니다. 시간이 오래 걸립니다.
- 읽어 둔 글자는 이 컴퓨터에만, 내 Windows 계정으로 암호화해서 둡니다. 주민등록번호의 마지막 여섯 자리는 두지 않습니다. 번호 전체를 치면 찾지만, 뒷부분만으로는 찾지 못합니다.
- 창을 닫으면 아무것도 돌지 않습니다. 방금 저장한 파일 하나를 다시 읽는 일만 예외입니다. [색인 모두 지우기]로 언제든 지울 수 있고, Meok을 제거하면 함께 지워집니다.

## 1.1.0 (2026-12-30)

Meok now reads scanned documents by itself and searches them for personal data. One press of a button reads the whole document, without an internet connection and without anything to install.

This version also corrects four faults that left private data behind on the computer or in the file, and a damaged or hostile PDF no longer blocks the window. Those corrections were prepared as 1.0.3, which was never published. An inspection of the whole program before this release found further faults. The one below matters for files that you have already redacted.

### If you redacted files with a version before 1.1.0

**Compare the redacted files with their originals.** Where the lines of a text stand close together, a redaction could also delete letters of the line above and the line below, and the next letter where letters are set closely. It said nothing about it and reported a pass. With Helvetica and Times this happens up to a line spacing of about 1.2 times the size of the letters, which is usual for English text; other fonts differ. What was marked was removed; the fault took too much, not too little. Redact such a file again from the original.

**Do the same with a file in which you edited text, stamped pages or pressed Ctrl+Z after the search and before you applied the redaction.** The marks stayed where the text had been. A part of a number or a name could stay in the file, other words could go in its place, and the result could still say that nothing was left.

**Look at the title and the bookmarks where two removed names begin alike**, such as Lee Min and Lee Minjung. The end of the longer one could stay there, as in "***jung", and the result could still be a pass.

### If you deleted pages or split files with a version before 1.1.0

**What was on a removed page could stay in the file.** This happened when something in the rest of the document still led to that page: a button or a field of a form, a comment, a print setting, or a list of pictures and fonts that all pages share. The page was no longer shown, but a program that reads the raw file could still find its text or its pictures. If you took pages out because of what was on them, take them out of the original again with this version.

### If you used "Open without history" or cleared an author with a version before 1.1.0

- **Look in the backup folder** (`%LOCALAPPDATA%\Meok\backup`, or `data\backup` beside a portable Meok.exe). It can hold copies of files that you opened without history. They are deleted after 7 days unless you changed that; Tools > Settings > Backup > "Empty now" deletes every copy at once, those of your other files included.
- Such files can also be in the list of recent documents, if they had a password, or if you saved them from the page organiser. Remove them there with Delete.
- **An author, title, subject or keywords that you cleared or changed in the properties can still be in the file.** Open the file again with this version. A field that you had cleared is shown again if the file still holds it: clear it and save. A field that you had changed has to be changed once more.

### Scanned documents

- **Press "Read text" in the review panel once, and every page of the document that is a scan or holds a picture is read and searched** for names, resident numbers and telephone numbers. What is found is listed for review, marked on the page and removed like any other text. The command is in the menu as well: Redact > Read text in scanned pages.
- Several pages are read at the same time, and you can go on reading and scrolling meanwhile. Esc or the same button stops it; what was read by then is kept.
- Pages that lie askew or on their side, white text on black, fax pages, text under a red seal, and copies and close photographs of identity cards are read too. A picture that is pasted into a typed page is named and read with the rest.
- A number that was read with a digit too many or too few, or with a sign that is no digit, is listed with the badge "Unclear digits", so that you can look at it.
- When the check of the saved file can still read something in a picture, "Mark all remaining" finds and marks it. The command line does that by itself, up to three times.
- Ctrl+F also searches the scanned pages that were read. A name or number that you type is found there even where the reading has a space too many or a space instead of a dash.
- A redacted scan stays about as large as it was: a JPEG picture stays a JPEG. Until now it could grow to several times its size.
- `meok-cli pii-scan --ocr` and `redact --ocr` use the same reader. Where Windows has its own Korean text recognition, that reads the pages as well, and what either of the two finds is listed.

**Look at every scanned page yourself before you share it.** Handwriting and text that is faint, very small or under a stamp can be missed. The warning about this therefore stays on the result of every document with scanned pages or with a picture that is more than a plain area, and Meok never calls such a page safe.

### Redaction

- A redaction removes a letter only when its middle lies under the mark. Neighbouring lines and letters stay, also in slanted text and where the lines touch.
- **The list and the marks follow the page.** After a text edit, a stamp, an undo or a change in the page organiser the document is searched again, your ticks are kept, and a mark moves with the text under it. A mark whose text is gone is unticked and named in the panel. Apply never uses an old place.
- A click that is meant for a tool, such as editing text or placing a note, no longer takes the tick from a found item under it.
- A redaction that was undone before it was saved no longer makes every later save fail. The same holds when a page is taken out, moved or turned, or a line is edited, between a redaction and its save.
- The check of the saved file counts and lists every failure. When more than 400 places had been left on purpose, a number that was still in the file could go unnoticed.
- What the first of two redactions left on purpose and the second one marked no longer counts as left on purpose.
- There is no limit any more to the number of names, marks and entries of the allow list. The ninth name and the 401st mark were left out without a word.
- "Clean up for sharing" keeps the list that you have reviewed.
- Applying tens of thousands of marks at once takes about a second instead of seventeen.
- Words that the PDF format itself uses, such as Page, Contents or Font, can be removed from a text. The save was refused, because the check found the same word in the structure of the file.
- Where one name or text to remove is the beginning of another, such as Lee Min and Lee Minjung, nothing of the longer one stays in a title, a bookmark or a form field.
- All names in a list under 성명 are ticked, not only the first five, also when the table is set sideways on the page.
- Telephone and resident numbers are also found with unusual separators, with +82 in brackets, with a soft hyphen, and when they are broken over two lines of a table cell. A number that is split over two cells is listed. It is ticked only when its label and its check digit confirm it.
- Numbers and names in the default values, tooltips and choices of form fields are found and removed as well.
- Meok says so when a form, the bookmarks, the attachments, the page labels or the document properties are too large or nested too deeply to be read to the end.
- A confirmed name that is also part of a longer word, such as the name of a company, no longer blocks the save. The longer words are listed, unticked.
- The date of birth of one person that equals six digits of another person's number, and the name of a font's designer, no longer block the save either.
- Documents with many pages and many marks are redacted much faster: 1,000 pages with a mark on each took a minute and now take about three seconds.
- Six digits that turn up in the raw data of a picture by chance no longer stop a save.
- Everyday words, parts of addresses and names of cities and districts are listed less often as possible names.
- Words of legal language such as 손해배상, 하여금 and 형사사건 are no longer listed as possible names, also where a line break splits such a word. 배상 counts as a letter closing only at the end of a line, and a two-syllable word before it is listed unticked.
- The warnings of a result are grouped: one sentence for each kind, with its pages.

### Work that was lost

- **Text that is still being typed in a note or a line is saved with the document.** Closing, opening another file or exiting puts it in first and asks about unsaved changes. Until now it was lost.
- Ctrl+S, Ctrl+W, Ctrl+O and Ctrl+P work while a note, a line or the search box has the keyboard.
- A file that is opened right after another was closed stays open.
- A dialog stays open, with what was typed, when the scaling of the screen changes.
- Saving a document with about 15,000 bookmarks or more no longer ends the program without a message.
- Recent files no longer disappear when their list cannot be read for a moment.
- The boxes for editing a line or a note stay in sight at the edge of the window, and typing brings a line back that was scrolled away.
- A change of text that would push the end of the line over the edge of its table cell, or of the text area in a PDF printed from Chrome, is refused. Until now it was reported as done, and the end of the line no longer showed.

### Viewing and searching

- **Ctrl+F also finds what is typed into form fields and text boxes.**
- Files with thousands of comments show their first page at once, and an undo no longer waits for the whole list.
- Large zooms use much less memory: at 800 % about a fifth of what they used.
- The page stays in place in documents with pages of different sizes.
- OK in the watermark, header and page number dialogs no longer waits for previews.
- Ctrl+F and Ctrl+G show the toolbar when it is hidden. Long page labels are shown whole.
- Selecting, copying and highlighting use the text as it is after an edit. Until now it was the text from before.
- The end of a search leaves the keyboard where you are working, and the review panel stays closed when you closed it.

### Page organiser

- **"Extract" writes the selected pages as they are shown**: turned, in their new order, with pages of added files, and without the ones that you took out.
- An extract from a redaction that is not saved yet is checked like every save. Until now it was written without a check.
- Comments of an added file stay comments, with their text, their author and their answers. Until now only their appearance was left, and the text behind a note was lost without a message.
- Layers that are switched off in an added file stay off. Until now they could be shown.
- Splitting a long document into many parts, turning or moving many pages, and saving a file with very many objects take much less time.
- So do page numbers on a long document, and turning its form fields and comments into page content: 24,000 pages with a field each took 27 seconds and now take about 7.
- Changing text and adding text boxes in many places is several times faster, and each change needs a small part of the memory that it took.
- Every page in view gets its picture, also in a large window. A touchpad scrolls the pages.
- Opening a file over unsaved page changes works when you confirm it a second time.

### Private data

- A file that is opened without history no longer leaves a copy in the backup folder when it is saved. The first-save notice and the status bar say so: there is then no earlier version to go back to.
- It stays private when it is read again, opened with its password, or saved from the page organiser. Until now it could then appear among the recent documents, and a recovery copy of unsaved changes was kept.
- Windows is asked not to list such a file among its own recent files when it is chosen or saved in a file dialog.
- A comment whose text or author you change no longer keeps the old text in the formatted copy that some programs store with it.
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

- Meok searches for names, resident numbers and telephone numbers. The numbers of passports, bank cards and accounts, e-mail addresses and postal addresses are not searched for, in scans or elsewhere: mark them by hand.
- The text of a scan can be searched after it was read, but not selected or copied.
- The copies in the backup folder are matched by file name. A file of the same name from another folder is counted and deleted with them, and copies made under another name are not found.
- Windows and other programs, such as a PDF viewer that Meok hands a file to, may keep records of their own.
- The name of a layer stays in the file when the last page that used the layer is removed. What was drawn on the layer goes with the page.
- Files, sounds and films attached to a page of an added file come along as a picture only.
- Deleting a file does not wipe the disk.

### 한국어 요약

- **스캔한 문서도 읽어서 개인정보를 찾습니다.** 개인정보 검토 창에서 [글자 인식]을 한 번 누르면 문서 전체의 스캔한 쪽과 그림을 모두 읽습니다. 인터넷도, 따로 설치할 것도 필요 없습니다. 읽는 동안 다른 쪽을 볼 수 있고, Esc로 멈춥니다.
- 비스듬하거나 옆으로 누운 쪽, 팩스, 신분증 사본, 빨간 도장이 찍힌 글자, 본문에 붙여 넣은 그림도 읽습니다. 숫자를 확실히 읽지 못한 번호는 "글자 불확실" 표시를 달아 목록에 올립니다.
- **스캔한 쪽은 공유하기 전에 반드시 눈으로 확인하세요.** 손글씨, 흐리거나 아주 작은 글자, 도장에 덮인 글자는 놓칠 수 있습니다.
- 여권 번호, 카드 번호, 계좌 번호, 이메일, 주소는 찾지 않습니다. 영역을 직접 지정해 가리세요.
- **1.0.2까지의 판으로 가린 파일은 원본과 비교해 보세요.** 줄 간격이 좁은 글에서는 가린 곳의 위아래 줄이나 바로 옆의 글자까지 말없이 지워질 수 있었습니다. 가려야 할 내용은 모두 지워졌고, 남아야 할 글자가 더 지워진 것입니다. 빠진 글자가 있으면 원본에서 다시 가리세요.
- **가릴 곳을 찾은 뒤 본문을 고치거나 되돌리고 나서 적용한 파일도 원본과 비교해 보세요.** 1.0.2까지는 글자가 옮겨 가도 가림 표시가 옛 자리에 남아서 엉뚱한 곳이 지워지고 번호나 이름의 일부가 남을 수 있었습니다. 그래도 검증을 통과했다고 나올 수 있었습니다. 이제 목록과 표시가 글자를 따라가고, 글자가 없어진 표시는 창에서 알립니다.
- 가린 이름 가운데 하나가 다른 이름의 앞부분과 같았다면(예: 이민과 이민정) 문서 제목과 책갈피도 확인해 보세요. 1.0.2까지는 긴 이름의 끝 글자가 그곳에 남을 수 있었습니다.
- **1.0.2까지의 판으로 쪽을 삭제하거나 나눈 파일에는 뺀 쪽의 글자나 그림이 보이지 않게 남아 있을 수 있습니다.** 양식의 단추, 댓글, 모든 쪽이 함께 쓰는 그림 목록이 그 쪽과 이어져 있던 경우입니다. 내용 때문에 뺀 쪽이라면 원본에서 이 판으로 다시 빼세요.
- **메모나 본문을 입력하던 중에 저장하거나 닫아도 입력한 내용이 사라지지 않습니다.** 입력 중에도 Ctrl+S, Ctrl+W, Ctrl+O, Ctrl+P가 듣습니다.
- **Ctrl+F가 양식 칸과 글상자에 입력한 글자도 찾습니다.**
- 쪽 정리의 [추출]은 화면에 보이는 그대로 내보냅니다. 돌린 쪽, 바꾼 순서, 추가한 파일의 쪽이 그대로 들어갑니다.
- 다른 PDF의 쪽을 더하면 댓글이 내용과 답글까지 그대로 따라오고, 꺼져 있던 레이어는 꺼진 채로 남습니다. 긴 문서를 여러 개로 나누거나 많은 쪽을 돌리고 옮기는 일도 훨씬 빨라졌습니다.
- 가림을 적용했다가 되돌린 뒤 저장이 계속 막히던 문제를 고쳤습니다. 이름은 여덟 개, 표시는 400개를 넘으면 말없이 빠지던 제한도 없앴습니다.
- "성명" 아래의 명단은 끝까지 읽어서 고릅니다. 표의 칸 안에서 두 줄로 나뉜 번호, 특이한 구분 기호나 (+82)가 붙은 번호도 찾습니다. 양식의 기본값, 도움말, 선택 목록에 든 이름과 번호도 찾아 지웁니다.
- 댓글이 수천 개인 파일이 바로 열리고, 크게 확대할 때 메모리를 훨씬 적게 씁니다. 쪽과 표시가 많은 문서도 빠르게 가립니다.
- 스캔한 문서를 가려도 파일이 커지지 않습니다. 그림 데이터에서 우연히 나온 숫자 때문에 저장이 막히던 문제도 고쳤습니다.
- **1.0.2까지는 "기록 없이 열기"로 연 파일도 저장하면 백업 폴더에 사본이 남았습니다.** `%LOCALAPPDATA%\Meok\backup` 폴더를 확인하세요(휴대용은 Meok.exe 옆 `data\backup`). 7일이 지나면 지워지고, 도구 > 설정 > 백업의 [지금 비우기]는 다른 파일의 백업까지 모두 지웁니다.
- 기록 없이 연 파일이 다시 읽기, 암호 입력, 쪽 정리의 저장 뒤에 최근 문서와 복구본에 남던 문제를 고쳤습니다. 최근 문서에 남은 항목은 Delete로 빼세요.
- 가리기 전에 저장해 둔 이전 백업이 남아 있으면 검증 결과 창에서 알리고, 지울지 고를 수 있습니다. 저절로 지우지는 않습니다. 원본의 마지막 사본일 수 있기 때문입니다.
- **문서 정보에서 지운 작성자 이름이 파일 안의 다른 자리(XMP)에 남던 문제를 고쳤습니다.** 1.0.2까지의 판에서 지운 파일을 이 판으로 다시 열면 남아 있는 이름이 보입니다. 한 번 더 지우고 저장하세요.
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
