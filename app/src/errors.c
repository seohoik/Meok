/* errors.c: every error a person can meet, as one table, and the one place that shows it (design 6.9, 6.1 item 5; WP-1.20).
 *
 * A message names the cause and then the fix, in one sentence each, in the language of the window. The codes are the stable prefixes of
 * mk_last_error() ("FILE_LOCKED: ...") plus the few the shell makes itself (UNSAVED, STALE, NO_DOCUMENT). err_show() is the only function
 * that puts an error in front of a person: it counts it, writes it in a small ledger (the state file shows the last ones, so a test can see
 * that each error was shown exactly once) and sends the sentence to ONE place:
 *   ERR_SCREEN  the canvas, for a document that did not open (a grey canvas with the sentence on a white card, design 6.2)
 *   ERR_STATUS  the left side of the status bar
 *   ERR_DIALOG  the message line of the open dialog (the status bar and the canvas stay as they were)
 * so no sentence is ever shown in the status bar and on the canvas at once. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dialogs.h"

typedef struct { const char *code; const wchar_t *ko, *en; } ErrRow;

static const ErrRow k_err[] = {
    /* opening */
    {"FILE_NOT_FOUND", L"파일을 찾을 수 없습니다. 이름과 위치를 확인한 뒤 다시 여세요.", L"The file was not found. Check the name and location, then open it again."},
    {"CANNOT_READ", L"파일을 읽지 못했습니다. 읽기 권한을 확인하거나 다른 곳에 복사한 뒤 그 사본을 여세요.", L"The file could not be read. Check your access to it, or copy it elsewhere and open the copy."},
    {"FILE_LOCKED", L"다른 프로그램이 이 파일을 쓰고 있어 읽지 못했습니다. 그 프로그램에서 파일을 닫은 뒤 다시 여세요.", L"The file is in use by another program. Close it there and open it again."},
    {"FILE_TOO_LARGE", L"파일이 너무 큽니다. 2 GB 이하의 파일만 열 수 있습니다.", L"The file is too large. Files up to 2 GB can be opened."},      /* WP-2.4: above 256 MB a file is read in place (design 4.3) */
    {"PASSWORD_REQUIRED", L"암호가 필요한 문서입니다. 암호를 입력하세요.", L"This document needs a password. Enter it."},
    {"PASSWORD_WRONG", L"암호가 맞지 않습니다. 다시 입력하세요.", L"Wrong password. Enter it again."},
    {"NOT_PDF", L"PDF 파일이 아닙니다. 다른 파일을 선택하세요.", L"This is not a PDF file. Choose another file."},
    {"DAMAGED", L"파일이 손상되어 읽을 수 없습니다. 다른 사본으로 여세요.", L"The file is damaged and cannot be read. Open another copy."},
    {"LOCATION_UNAVAILABLE", L"파일 위치에 연결할 수 없습니다(%ls). 연결된 뒤 다시 시도하거나 다른 위치에 저장하세요.", L"The location is unavailable (%ls). Reconnect and try again, or use another location."},
    /* saving */
    {"TARGET_EXISTS", L"같은 이름의 파일이 이미 있어 저장하지 못했습니다. 다른 이름으로 저장하세요.", L"A file with that name already exists, so nothing was saved. Save under another name."},
    {"TARGET_READONLY", L"이 파일은 읽기 전용이라 저장하지 못했습니다. 읽기 전용 표시를 지우거나 다른 이름으로 저장하세요.", L"The file is read-only, so it was not saved. Clear the read-only flag or save under another name."},
    {"TARGET_LOCKED", L"다른 프로그램이 이 파일을 쓰고 있어 저장하지 못했습니다. 그 프로그램에서 파일을 닫거나 다른 이름으로 저장하세요.", L"The file is in use by another program. Close it there or save under another name."},
    {"FOLDER_READONLY", L"이 폴더에는 파일을 만들 수 없어 저장하지 못했습니다. 쓸 수 있는 폴더에 저장하세요.", L"Files cannot be created in this folder, so nothing was saved. Save in a folder you can write to."},
    {"FOLDER_MISSING", L"저장할 폴더가 없어 저장하지 못했습니다. 있는 폴더를 골라 저장하세요.", L"The folder does not exist, so nothing was saved. Choose an existing folder."},
    {"DISK_FULL", L"디스크 공간이 부족해 저장하지 못했습니다. 공간을 확보하거나 다른 드라이브에 저장하세요.", L"The disk is full, so nothing was saved. Free some space or save on another drive."},
    {"WRITE_FAILED", L"파일을 쓰는 중 문제가 생겨 저장하지 못했습니다. 원본은 그대로입니다. 다른 위치에 저장해 보세요.", L"Writing the file failed. The original is unchanged. Try another location."},
    {"VALIDATION_FAILED", L"저장한 파일을 다시 읽어 확인하지 못해 저장하지 않았습니다. 원본은 그대로입니다. 다른 이름으로 저장해 보세요.", L"The saved file did not pass the check, so nothing was saved. The original is unchanged. Try another name."},
    {"BACKUP_FAILED", L"이전 파일을 백업 폴더에 복사하지 못해 저장하지 않았습니다. 원본은 그대로입니다. 백업 폴더를 확인하거나 설정에서 백업을 끄세요.", L"The previous version could not be copied to the backup folder, so nothing was saved. Check the backup folder or turn backups off in Settings."},
    {"OWNER_PASSWORD_REQUIRED", L"이 문서는 편집이 제한되어 있습니다. 소유자 암호를 입력하면 편집할 수 있습니다.", L"Editing is restricted. Enter the owner password."},
    {"DAMAGED_SOURCE", L"원본 파일이 손상되어 일부만 읽었기 때문에 덮어쓸 수 없습니다. 원본은 그대로 두고 새 파일로 저장하세요.", L"The original is damaged and was only partly read, so it is not overwritten. Save as a new file."},
    {"CHANGED_ON_DISK", L"열어 두는 사이에 다른 프로그램이 이 파일을 바꿨기 때문에 덮어쓰지 않았습니다. 바뀐 내용을 잃지 않도록 다른 이름으로 저장하세요.", L"The file was changed by another program while it was open here, so it was not overwritten. Save under another name so those changes are not lost."},
    {"TEMP_LOCKED", L"다른 프로그램(바이러스 검사 등)이 저장 중인 임시 파일을 붙잡고 있어 저장하지 못했습니다. 원본은 그대로입니다. 잠시 뒤 다시 저장하세요.", L"Another program, such as a virus scanner, is holding the temporary copy, so nothing was saved. The original is unchanged. Wait a moment and save again."},
    {"REPLACE_FAILED", L"저장하는 중에 원래 파일이 없어졌거나 바뀌었습니다. 새 내용은 같은 폴더에 .kept 파일로 남겨 두었고, 백업을 켜 두었다면 이전 내용은 백업 폴더에 있습니다. 두 파일을 열어 확인하세요.", L"The original file went missing or changed while it was being saved. The new version is kept in the same folder as a .kept file, and the previous version is in the backup folder if backups are on. Open them to check."},
    {"CANCELLED", L"저장을 취소했습니다. 원본은 그대로입니다.", L"The save was cancelled. The original is unchanged."},
    {"RELOAD_FAILED", L"파일은 저장했지만 다시 읽지 못했습니다. 문서를 닫았다가 다시 여세요.", L"The file was saved but could not be read back. Close the document and open it again."},
    {"PATH_INVALID", L"파일 이름이나 위치가 올바르지 않습니다. 이름에 \\ / : * ? \" < > | 가 없는지 확인하세요.", L"The file name or location is not valid. Check that the name has none of \\ / : * ? \" < > |."},
    {"PATH_TOO_LONG", L"경로가 너무 깁니다. 더 짧은 이름이나 위치에 저장하세요.", L"The path is too long. Use a shorter name or location."},
    {"PASSWORD_EMPTY", L"열기 암호나 권한 암호 중 하나는 입력해야 합니다. 암호를 입력하세요.", L"Enter an open password or an owner password."},
    {"PASSWORD_MISMATCH", L"두 암호가 서로 다릅니다. 같은 암호를 다시 입력하세요.", L"The two passwords differ. Enter the same password twice."},
    {"UNSAVED", L"저장하지 않은 변경 사항이 있습니다. 먼저 저장한 뒤 다시 시도하세요.", L"There are unsaved changes. Save first, then try again."},
    /* stamps, tools, annotations */
    {"PAGE_RANGE", L"쪽 범위가 올바르지 않습니다. 이 문서에 있는 쪽으로 2, 5-7, 13- 처럼 쓰세요.", L"The page range is not valid. Use pages of this document, like 2, 5-7, 13-."},
    {"STAMP_EMPTY", L"도장에 넣을 글자가 없습니다. 글자를 입력하세요.", L"There is no text to stamp. Type some text."},
    {"STAMP_NO_PAGES", L"도장을 넣을 쪽이 없습니다. 쪽 범위와 홀수·짝수 선택을 확인하세요.", L"No page is selected for the stamp. Check the page range and odd or even."},
    {"STAMP_NOT_FOUND", L"그 도장은 이미 없습니다. 목록을 다시 열어 확인하세요.", L"That stamp is already gone. Open the list again."},
    {"STAMP_TOO_LONG", L"도장 글자가 너무 깁니다. 더 짧게 줄이세요.", L"The stamp text is too long. Shorten it."},
    {"STAMP_NAME_TAKEN", L"같은 이름의 도장이 이미 있습니다. 다른 이름을 쓰세요.", L"A stamp with that name exists. Use another name."},
    {"FONT_NOT_FOUND", L"이 PC에서 그 글꼴을 찾지 못했습니다. 글꼴 이름을 확인하거나 다른 글꼴을 고르세요.", L"That font is not installed on this PC. Check the name or choose another font."},
    {"FONT_NOT_EMBEDDABLE", L"이 글꼴은 파일에 넣을 수 없게 되어 있습니다. 다른 글꼴을 고르세요.", L"This font does not allow embedding. Choose another font."},
    {"GLYPH_MISSING", L"고른 글꼴에 없는 글자가 들어 있습니다. 다른 글꼴을 고르거나 그 글자를 빼세요.", L"The text has a character the font lacks. Choose another font or remove it."},
    {"FONT_LOADER_UNAVAILABLE", L"Windows 글꼴을 읽지 못했습니다. 한글 검색과 가림이 정확하지 않을 수 있어 작업을 멈췄습니다.", L"System fonts could not be loaded. Operation stopped."},
    {"ANNOT_NOT_FOUND", L"그 주석은 이미 없습니다. 주석 목록을 다시 확인하세요.", L"That annotation is already gone. Check the list again."},
    {"IMAGE_UNREADABLE", L"그림을 읽을 수 없습니다. PNG나 JPEG 파일을 고르세요.", L"The picture could not be read. Choose a PNG or JPEG file."},
    {"PASSWORD_CHARACTERS", L"암호에는 영문, 숫자, 기호만 쓸 수 있습니다(뷰어마다 한글 암호를 다르게 처리합니다). 한글을 지우세요.", L"Use only letters, digits and symbols in a password (viewers differ on other characters). Remove the others."},
    {"TOO_MANY_SOURCES", L"한 번에 붙일 수 있는 파일 수를 넘었습니다. 일부만 먼저 붙이세요.", L"Too many files were added at once. Add some first."},
    {"NOTHING_TO_UNDO", L"되돌릴 작업이 없습니다.", L"There is nothing to undo."},
    {"NOTHING_TO_REDO", L"다시 실행할 작업이 없습니다.", L"There is nothing to redo."},
    {"UNSUPPORTED", L"이 작업은 아직 지원하지 않습니다. 다른 방법을 고르세요.", L"This is not supported yet. Choose another way."},
    {"USAGE", L"입력한 값이 올바르지 않습니다. 값을 확인한 뒤 다시 시도하세요.", L"A value is not valid. Check it and try again."},
    {"STALE", L"그 사이 문서가 바뀌어 작업을 마치지 못했습니다. 다시 시도하세요.", L"The document changed meanwhile, so the task was not finished. Try again."},
    {"NO_DOCUMENT", L"열린 문서가 없습니다. 파일을 연 뒤 다시 시도하세요.", L"No document is open. Open a file and try again."},
    {"INTERNAL", L"프로그램 안에서 문제가 생겼습니다. 작업은 취소되었고 원본은 그대로입니다. 다시 시도하세요.", L"Something went wrong inside the program. The task was cancelled and the original is unchanged. Try again."},
    /* redaction (WP-1.16): shown by the review panel and the apply; the sentences that name pages or counts carry one %ls for it (err_show's subject) */
    {"SCAN_CANCELLED", L"찾기를 취소했습니다. 목록은 그대로입니다. 다시 찾으려면 [찾기]를 누르세요.", L"The scan was cancelled. The list is unchanged. Press Find to scan again."},
    {"APPLY_CANCELLED", L"가림 적용을 취소했습니다. 문서는 그대로입니다. 다시 적용하려면 [적용]을 누르세요.", L"The redaction was cancelled. The document is unchanged. Press Apply to try again."},
    {"NOTHING_TO_REDACT", L"가림 표시한 항목이 없어 적용하지 않았습니다. 개인정보를 찾거나 영역을 직접 지정한 뒤 다시 시도하세요.", L"Nothing is marked, so nothing was applied. Find personal data or mark an area, then try again."},
    {"SCANNED_PAGE", L"%ls쪽은 스캔이나 그림이라 글자를 아직 찾지 못했습니다. [글자 인식]을 누르면 모두 읽어서 찾습니다. 읽지 않으려면 영역을 직접 지정하세요.", L"Not searched yet: page %ls (a scan or a picture). Press Read text to read and search them all, or mark areas by hand."},
    {"TEXT_UNRELIABLE", L"%ls쪽은 글자 정보가 깨져 있어 자동 탐지를 믿을 수 없습니다. 영역을 직접 지정하거나 쪽 전체를 이미지로 가리세요.", L"Text on page %ls is broken, so automatic detection cannot be trusted. Mark areas by hand or redact the page as an image."},
    {"IMAGE_SHARED", L"같은 그림이 다른 쪽(%ls)에도 쓰여 그 쪽에는 원래 그림이 남아 있습니다. 그 쪽에도 영역을 표시하세요.", L"The same picture is used on other pages (%ls) and keeps its pixels there. Mark those places too."},
    {"FORM_VALUE_SHARED", L"가린 양식 칸의 값이 다른 쪽(%ls)에도 보여 파일에 그대로 남아 있습니다. 그 쪽에도 영역을 표시하세요.", L"A form field you covered is also shown on other pages (%ls), so its value stays in the file. Mark those places too."},
    {"NONPAGE_SCAN_INCOMPLETE", L"쪽 밖의 정보(양식·책갈피·첨부 파일 이름·문서 정보) 일부를 읽지 못해 목록에 빠진 항목이 있을 수 있습니다. 적용할 때 공유용 정리를 \u201C전체\u201D로 하세요.", L"Some data outside the pages (form fields, bookmarks, attachment names, properties) could not be read, so the list may lack items. Set sanitising to \u201CFull\u201D when you apply."},      /* 1.1 */
    {"NONPAGE_NOT_APPLIED", L"선택한 쪽 밖 항목 %ls개를 문서에서 지우지 못했습니다(주석·책갈피·문서 정보 등). 다시 찾은 뒤 적용하세요.", L"%ls selected items outside the pages (comments, bookmarks, properties) were not removed. Find again, then apply."},
    /* editing original text (WP-1.11 codes; shown by the text-edit screen, WP-1.17). Added by the lead at the WP-1.20 merge. */
    {"EDIT_INVISIBLE", L"스캔 문서의 글자는 그림이라 고칠 수 없습니다. 글상자 주석으로 내용을 덧붙이세요.", L"Text in a scanned page is a picture and cannot be edited. Add a text box comment instead."},
    {"EDIT_VERTICAL", L"세로쓰기 글자는 아직 고칠 수 없습니다. 글상자 주석으로 내용을 덧붙이세요.", L"Vertical text cannot be edited yet. Add a text box comment instead."},
    {"EDIT_NOT_PERMITTED", L"이 문서는 편집이 제한되어 있습니다. 소유자 암호를 입력하면 편집할 수 있습니다.", L"Editing is restricted. Enter the owner password."},        /* WP-2.9 (D4): design 6.9, for every change, not only a text edit */
    {"EDIT_SELFCHECK", L"고치면 주변 글자가 달라질 수 있어 취소했습니다. 문서는 그대로입니다. 더 짧은 범위를 골라 다시 고쳐 보세요.", L"The edit was cancelled because nearby text could change. The document is unchanged. Try a shorter piece of text."},
    {"EDIT_GLYPH_MISSING", L"이 글자를 표시할 글꼴이 없어 고치지 못했습니다. 다른 글자로 바꾸거나 설정에서 대체 글꼴을 고르세요.", L"No font can show this character, so the text was not changed. Use another character or choose a fallback font in Settings."},
    {"RUN_OVERFLOW", L"새 글자가 길어 오른쪽 글자와 겹치므로 고치지 않았습니다. 글자를 줄이거나 겹쳐도 고치기를 고르세요.", L"The new text is too long and would overlap the text to its right, so nothing was changed. Shorten it, or choose to edit anyway."},
    {"EDIT_SPANS_RUNS", L"고를 글자가 줄이나 칸, 글꼴이 다른 부분에 걸쳐 있습니다. 한 줄 안에서 같은 모양의 글자만 골라 고치세요.", L"The text crosses a line, a cell or a change of font. Select text within one line of the same style."},
    {"EDIT_STALE", L"글자를 읽은 뒤 쪽이 바뀌었습니다. 글자를 다시 눌러 고치세요.", L"The page changed after the text was read. Click the text again."},
    {"EDIT_BAD_TEXT", L"새 글자에 줄바꿈이나 제어 문자가 있어 고치지 않았습니다. 한 줄로 입력하세요.", L"The new text has a line break or a control character, so nothing was changed. Type it on one line."},
    {"EDIT_FAILED", L"글자를 배치하지 못해 고치지 않았습니다. 문서는 그대로입니다. 다른 글자로 다시 해 보세요.", L"The text could not be laid out, so nothing was changed. The document is unchanged. Try different text."},
    {"NO_TEXT", L"이 자리에는 고칠 글자가 없습니다. 글자 위를 누르세요.", L"There is no text here to edit. Click on the text."},
    /* verification (WP-1.8 codes; shown by the redaction screen, WP-1.16). Added by the lead at the WP-1.8 merge. */
    {"VERIFY_FAILED", L"검증에서 지워야 할 내용이 남은 것이 확인되어 저장하지 않았습니다. 원본은 그대로입니다. 검증 결과에서 남은 곳을 확인하세요.", L"Verification found content that had to go, so nothing was saved. The original is unchanged. See the result for where it remains."},
    {"VERIFY_ERROR", L"저장할 파일을 검증하지 못해 저장하지 않았습니다. 원본은 그대로입니다. 다시 시도하세요.", L"The file could not be verified, so nothing was saved. The original is unchanged. Try again."},
    /* robustness (WP-2.4): a file above 256 MB is opened and saved in place, but a task that needs the whole file in memory (the redaction verifier, extract and split) is refused */
    {"FILE_TOO_LARGE_TASK", L"이 작업은 256 MB가 넘는 파일에서는 할 수 없습니다. 원본은 그대로입니다. 파일을 나누거나 용량을 줄인 뒤 다시 하세요.", L"This task cannot be done on a file over 256 MB. The original is unchanged. Split the file or shrink it, then try again."},
    /* text recognition of scanned pages (WP-2.5; Windows.Media.Ocr, optional): the fix is always the same, mark the area by hand */
    {"OCR_UNAVAILABLE", L"이 PC에서는 그림 속 글자 인식을 쓸 수 없습니다. 영역을 직접 지정하세요.", L"Text recognition in pictures is not available on this PC. Mark areas by hand."},
    {"OCR_NO_LANGUAGE", L"이 PC에 한국어 글자 인식 기능이 없습니다. Windows 설정에서 한국어 언어 기능을 설치하거나 영역을 직접 지정하세요.", L"This PC has no Korean text recognition. Install the Korean language feature in Windows settings, or mark areas by hand."},
    {"OCR_FAILED", L"그림 속 글자를 읽지 못했습니다. 영역을 직접 지정하세요.", L"The text in the picture could not be read. Mark areas by hand."},
    {"OCR_PAGES_FAILED", L"%ls쪽은 글자 인식으로 읽지 못했습니다. 영역을 직접 지정하세요.", L"Could not be read by text recognition: page %ls. Mark areas by hand."},      /* 1.1 */
    {"OCR_HARD", L"특히 %ls쪽에는 알아보기 어려운 글자가 있습니다. 꼼꼼히 확인하세요.", L"Hard to read in places: page %ls. Check these with care."},
    {"OCR_RENDER", L"이 쪽을 글자 인식용 그림으로 만들지 못했습니다. 영역을 직접 지정하세요.", L"The page could not be prepared for text recognition. Mark areas by hand."},
    /* the recovery snapshot (WP-2.8; recovery.c, mk_recover.c, decision 0012): cause first, then what to do */
    {"RECOVERY_WRITE_FAILED", L"저장하지 않은 변경 내용의 복구본을 만들지 못했습니다. 프로그램이 갑자기 닫히면 변경 내용을 잃을 수 있으니 중간중간 직접 저장하고, 디스크 공간을 확인하세요.", L"The recovery copy of your unsaved changes could not be made. If the program closes suddenly you could lose them, so save now and then and check the disk space."},
    {"RECOVERY_NOT_FOUND", L"복구본이 없습니다(이미 삭제되었습니다). 파일을 그대로 열었습니다.", L"There is no recovery copy (it was already deleted). The file was opened as it is."},
    {"RECOVERY_CORRUPT", L"복구본이 손상되어 쓸 수 없습니다. 원본은 그대로이며 복구본은 삭제했습니다.", L"The recovery copy is damaged and cannot be used. The original is unchanged and the copy was deleted."},
    {"RECOVERY_UNREADABLE", L"복구본을 지금 읽지 못해 그대로 두었습니다. 원본 파일을 열었으며 다음에 다시 복구를 시도할 수 있습니다.", L"The recovery copy could not be read right now and was kept. The original file was opened; you can try recovering again later."},
    {"RECOVERY_RELOAD_FAILED", L"복구본을 문서로 다시 열지 못했습니다. 원본은 그대로이며 복구본은 지우지 않고 %ls 폴더에 남겨 두었습니다. 파일을 다시 열면 복구할지 다시 묻습니다. 필요 없을 때만 그 질문에서 [삭제]를 고르세요.", L"The recovery copy could not be opened as a document. The original is unchanged and the copy was not deleted: it is still in the folder %ls. Open the file again and you are asked once more; choose Delete in that question only if you do not need it."},
    {"RECOVERY_IN_USE", L"이 문서가 다른 Meok 창에서 열려 있어 복구하지 않았습니다. 그 창을 닫은 뒤 다시 여세요.", L"The document is open in another Meok window, so nothing was recovered. Close that window and open it again."},
    {"RECOVERY_ORIGINAL_CHANGED", L"복구본을 만든 뒤 원본 파일이 바뀌어 복구하지 못했습니다. 복구본은 바뀐 파일에 맞지 않으니 삭제하세요.", L"The file changed after the recovery copy was made, so it cannot be recovered. The copy does not fit the changed file; delete it."},
    {"RECOVERY_ORIGINAL_MISSING", L"원본 파일을 찾을 수 없어 복구하지 못했습니다. 파일을 원래 자리에 다시 둔 뒤 여세요.", L"The original file was not found, so nothing was recovered. Put the file back in its place and open it again."},
    {"RECOVERY_ORIGINAL_UNREADABLE", L"원본 파일을 읽을 수 없어 복구하지 못했습니다. 읽기 권한을 확인한 뒤 다시 여세요.", L"The original file could not be read, so nothing was recovered. Check your access to it and open it again."},
    /* WP-2.7 (polish): a valid file that this version cannot read is not damaged; a scan that was read by text recognition; a picture page with some real text */
    {"COMPRESSION_UNSUPPORTED", L"이 파일은 Meok이 읽지 못하는 압축(Brotli)을 쓰고 있습니다. 파일은 손상되지 않았으니 다른 PDF 프로그램에서 열거나 원본 프로그램에서 PDF 1.7로 다시 내보내세요.", L"This file uses a compression (Brotli) that Meok cannot read. The file is not damaged: open it in another PDF viewer, or export it again as PDF 1.7."},
    {"SCANNED_PAGE_OCR", L"%ls쪽의 스캔이나 그림은 글자 인식으로 읽어서 찾았습니다. 흐리거나 도장에 덮인 글자는 놓칠 수 있습니다. 표시한 자리와 나머지를 눈으로 직접 확인하세요.", L"Read by text recognition: page %ls (a scan or a picture). Text that is faint or under a stamp can be missed. Check the marks and the rest of each page by eye."},
    {"SOURCE_RESTRICTED", L"이 파일은 편집이 제한되어 있어 다른 문서에 넣을 수 없습니다. 소유자 암호로 제한을 푼 뒤 넣으세요.", L"This file restricts editing, so its pages cannot be put into another document. Lift the restriction with the owner password, then add it."},      /* WP-2.9 (C85) */
    {"STAMP_UNKNOWN_TOKEN", L"알 수 없는 표시가 있습니다: %ls. 쓸 수 있는 표시: {page}, {pages}, {date}, {file}, {bates}. 고치거나 지운 뒤 다시 넣으세요.", L"Unknown token: %ls. Valid tokens: {page}, {pages}, {date}, {file}, {bates}. Correct or remove it, then apply again."},      /* WP-2.9 (C70) */
    {"PICTURE_PAGE", L"%ls쪽에는 그림이 있습니다. 그림 속 글자는 아직 찾지 못했습니다. [글자 인식]을 누르면 함께 읽어서 찾습니다.", L"There is a picture on page %ls. Text inside it has not been searched yet. Press Read text to read and search it too."},
};
#define NROWS ((int)(sizeof k_err / sizeof k_err[0]))

int err_table_size(void) { return NROWS; }
const char *err_table_code(int i) { return i >= 0 && i < NROWS ? k_err[i].code : ""; }

const wchar_t *err_text(const char *code)
{
    int i;
    for (i = 0; i < NROWS; i++) if (code && !strcmp(k_err[i].code, code)) return ui_is_ko() ? k_err[i].ko : k_err[i].en;
    return NULL;
}

void err_split(const char *e, char *code, size_t ncode, char *msg, size_t nmsg)
{
    const char *colon = e ? strchr(e, ':') : NULL;
    snprintf(msg, nmsg, "%s", colon && colon[1] == ' ' ? colon + 2 : (e ? e : ""));
    snprintf(code, ncode, "%.*s", colon ? (int)(colon - e) : 0, e ? e : "");
    if (!code[0]) snprintf(code, ncode, "INTERNAL");
}

/* ------------------------------------------------------------------ the one place */

typedef struct { int seq, where; char code[40]; wchar_t text[400]; } Led;
static Led g_led[24];
static int g_total;

int err_count(void) { return g_total; }

void err_show(const char *code, const char *detail_en, const char *subject, int where)
{
    wchar_t text[400];
    const wchar_t *t = err_text(code);
    Led *l = &g_led[g_total % 24];
    (void)detail_en;
    if (!t) { t = err_text("INTERNAL"); }
    if (code && wcsstr(t, L"%ls") && strcmp(code, "LOCATION_UNAVAILABLE")) {                /* WP-1.16: a sentence that names pages or a count: the subject is that text */
        wchar_t *su = subject ? app_utf8_to_w(subject) : NULL;
        _snwprintf(text, 400, t, su ? su : L"");
        free(su);
    } else if (code && !strcmp(code, "LOCATION_UNAVAILABLE")) {                           /* design 6.9, "Network path gone": the drive is named */
        wchar_t drive[80] = L"?", *p = subject ? app_utf8_to_w(subject) : NULL;
        if (p && p[0] && p[1] == L':') { drive[0] = p[0]; drive[1] = L':'; drive[2] = 0; }                 /* T: */
        else if (p && p[0] == L'\\' && p[1] == L'\\') { wchar_t *e = wcschr(p + 2, L'\\'); if (e) *e = 0; _snwprintf(drive, 80, L"%ls", p); }     /* \\server */
        free(p);
        _snwprintf(text, 400, t, drive);
    } else _snwprintf(text, 400, L"%ls", t);
    l->seq = ++g_total;
    l->where = where;
    snprintf(l->code, sizeof l->code, "%s", code ? code : "");
    _snwprintf(l->text, 400, L"%ls", text);
    if (where == ERR_SCREEN) { frame_notice(L""); canvas_doc_failed(text); }
    else if (where == ERR_DIALOG && dlg_is_open()) dlg_message(text, 1);
    else frame_notice(text);
}

void err_dump(mk_json_out *j)
{
    int i, first = g_total > 24 ? g_total - 24 : 0;
    mk_json_begin_object(j);
    mk_json_kint(j, "count", g_total);
    mk_json_kint(j, "table", NROWS);
    mk_json_key(j, "last");
    mk_json_begin_array(j);
    for (i = first; i < g_total; i++) {
        const Led *l = &g_led[i % 24];
        char *u = app_w_to_utf8(l->text);
        mk_json_begin_object(j);
        mk_json_kint(j, "seq", l->seq);
        mk_json_kstr(j, "code", l->code);
        mk_json_kstr(j, "where", l->where == ERR_SCREEN ? "screen" : l->where == ERR_DIALOG ? "dialog" : "status");
        mk_json_kstr(j, "text", u ? u : "");
        mk_json_end_object(j);
        free(u);
    }
    mk_json_end_array(j);
    mk_json_key(j, "codes");                                                              /* every code of the table with both languages (a test reads them) */
    mk_json_begin_array(j);
    for (i = 0; i < NROWS; i++) {
        char *ko = app_w_to_utf8(k_err[i].ko), *en = app_w_to_utf8(k_err[i].en);
        mk_json_begin_object(j);
        mk_json_kstr(j, "code", k_err[i].code);
        mk_json_kstr(j, "ko", ko ? ko : "");
        mk_json_kstr(j, "en", en ? en : "");
        mk_json_end_object(j);
        free(ko); free(en);
    }
    mk_json_end_array(j);
    mk_json_end_object(j);
}
