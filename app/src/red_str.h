/* red_str.h: the strings of the redaction screen, Korean and English side by side (design 6.8, appendix D). One list, two tables (redact_ui.c rs()). */
#define RSTR(X) \
    X(R_TITLE, L"개인정보 검토", L"Personal data review") \
    X(R_FIND, L"찾기 ▸", L"Find ▸") \
    X(R_RESCAN, L"다시 찾기 ▸", L"Find again ▸") \
    X(R_TYPES, L"유형:", L"Types:") \
    X(R_T_NAME, L"이름", L"Name") X(R_T_RRN, L"주민번호", L"Resident no.") X(R_T_PHONE, L"전화", L"Phone") X(R_T_OTHER, L"기타…", L"Other…") \
    X(R_ADDNAME, L"이름 추가:", L"Add a name:") X(R_LATIN, L"영문:", L"Latin:") X(R_LATIN_HINT, L"비우면 자동", L"blank: automatic") X(R_NAME_HINT, L"홍길동", L"Hong Gildong") \
    X(R_NAMES_ADDED, L"찾을 이름:", L"Names:") \
    X(R_RRN_MODE, L"주민번호 가림:", L"Resident no. mask:") X(R_RRN6, L"뒤 6자리", L"Last 6") X(R_RRN7, L"뒤 7자리", L"Last 7") X(R_RRNF, L"전체", L"All") \
    X(R_REP, L"대표번호(15xx·16xx·18xx·080)도 포함", L"Include 15xx, 16xx, 18xx, 080 numbers") \
    X(R_G_RRN, L"주민등록번호", L"Resident numbers") X(R_G_PHONE, L"전화번호", L"Phone numbers") X(R_G_NAME, L"이름", L"Names") \
    X(R_G_MAYBE, L"이름일 수 있음 (확인 필요)", L"Possible names (check)") X(R_G_OTHER, L"기타", L"Other") \
    X(R_G_NONPAGE, L"문서 정보·주석·책갈피", L"Info, comments, bookmarks") X(R_G_MANUAL, L"직접 지정한 영역", L"Areas you marked") \
    X(R_COUNT, L"%d개 중 %d개 선택", L"%d of %d selected") \
    X(R_FOOT, L"선택 %d개 · 쪽 %d곳", L"%d selected · %d pages") \
    X(R_AREA, L"영역 직접 추가", L"Add an area") X(R_APPLY, L"적용 ▸", L"Apply ▸") \
    X(R_EMPTY, L"[찾기]를 누르면 이 목록이 채워집니다. 찾기만으로는 아무것도 지워지지 않습니다.", L"Press Find to fill this list. Finding changes nothing in the file.") \
    X(R_NONE_FOUND, L"찾은 항목이 없습니다. 영역을 직접 지정할 수 있습니다.", L"Nothing found. You can mark areas by hand.") \
    X(R_SCANNING, L"찾는 중… %d / %d쪽 (Esc: 취소)", L"Scanning… %d of %d pages (Esc cancels)") \
    X(R_SCAN_DONE, L"찾기 완료: %d개 · %d ms", L"Scan finished: %d items · %d ms") X(R_SCAN_DONE2, L"찾기 완료: %d개", L"Scan finished: %d items") \
    X(R_SCAN_NAMES, L"확인한 같은 이름 %d개를 모든 곳에서 찾았습니다.", L"Names you confirmed are sought everywhere: %d") \
    X(R_CH_MOBILE, L"휴대", L"Mobile") X(R_CH_LAND, L"일반", L"Landline") X(R_CH_FAX, L"팩스", L"Fax") X(R_CH_OTHER, L"기타", L"Other") \
    X(R_B_CHECK, L"확인", L"Check") X(R_B_ALLOW, L"허용 목록", L"Allow list") X(R_B_MASKED, L"이미 가림", L"Masked") X(R_B_LONG, L"긴 번호의 일부", L"Part of a longer number") \
    X(R_B_ACCT, L"계좌번호 가능", L"Account?") X(R_B_OCR, L"OCR 기준", L"OCR pos.") X(R_B_INSIDE, L"단어 안", L"In a word") \
    X(R_PAGE, L"%d쪽", L"p. %d") X(R_B_SCANPAGE, L"스캔", L"Scan") \
    X(R_M_AREA, L"%d쪽 영역", L"Area, page %d") X(R_M_RASTER, L"%d쪽 전체를 이미지로 가림", L"Page %d as an image") X(R_M_CHARS, L"글자 %d줄", L"%d text runs") \
    X(R_M_RASTER_NOTE, L"이 쪽은 그림으로 바뀌어 글자 검색과 복사가 되지 않습니다.", L"This page becomes a picture: text search and copy stop working.") \
    X(R_W_INFO, L"문서 정보", L"Document info") X(R_W_XMP, L"XMP", L"XMP") X(R_W_ANN_C, L"주석 내용", L"Comment text") X(R_W_ANN_A, L"주석 작성자", L"Comment author") X(R_W_ANN_S, L"주석 제목", L"Comment subject") \
    X(R_W_LINK, L"링크", L"Link") X(R_W_ATT, L"첨부 파일", L"Attachment") X(R_W_FORM, L"입력 양식", L"Form field") X(R_W_BM, L"책갈피", L"Bookmark") X(R_W_OTHER, L"쪽 밖", L"Outside pages") \
    X(R_ST_MARKS, L"가림 표시 %d개", L"%d redaction marks") \
    X(R_N_ADDED, L"이름 추가: %ls", L"Name added: %ls") X(R_N_DUP, L"이미 추가한 이름입니다.", L"That name is already added.") \
    X(R_N_AREA_ON, L"영역 가림 표시: 쪽 위를 끌어 영역을 지정하세요. Esc로 끝냅니다.", L"Area mark: drag over a page. Esc ends it.") \
    X(R_N_AREA_OFF, L"영역 가림 표시를 끝냈습니다.", L"Area mark finished.") \
    X(R_N_MARKED, L"가림 표시를 넣었습니다. 적용하기 전에는 아무것도 지워지지 않습니다.", L"Mark added. Nothing is removed until you apply.") \
    X(R_N_UNMARKED, L"가림 표시를 지웠습니다.", L"Mark removed.") \
    X(R_N_ALLOW, L"허용 목록에 넣었습니다: %ls", L"Added to the allow list: %ls") X(R_N_ALLOW_NONE, L"이 항목은 허용 목록에 넣을 수 없습니다.", L"This item cannot go on the allow list.") \
    X(R_N_NOSEL, L"선택한 글자가 없습니다. 글자를 먼저 고르세요.", L"No text is selected. Select text first.") \
    X(R_N_RASTER, L"%d쪽을 이미지로 가리도록 표시했습니다.", L"Page %d is marked to become an image.") X(R_N_RASTER_OFF, L"%d쪽의 이미지 표시를 지웠습니다.", L"Page %d is no longer marked as an image.") \
    X(R_N_APPLIED, L"가림을 적용했습니다. 저장 전에는 Ctrl+Z로 되돌릴 수 있습니다.", L"Redaction applied. Ctrl+Z undoes it until it is saved.") \
    X(R_N_APPLYING, L"가림을 적용하는 중… %d / %d쪽 (Esc: 취소)", L"Applying… %d of %d pages (Esc cancels)") \
    X(R_N_APPLYING_SHORT, L"가림을 적용하는 중… (Esc: 취소)", L"Applying the redaction… (Esc cancels)") \
    X(R_N_SCANNING_SHORT, L"개인정보를 찾는 중… (Esc: 취소)", L"Finding personal data… (Esc cancels)") \
    X(R_W_LOST, L"문서가 바뀌어 찾을 수 없게 된 가림 표시가 %d개 있습니다(%ls쪽). 지금은 지워지지 않습니다. 그 자리를 확인하고 필요하면 다시 표시하세요.", L"Marks lost because the document changed: %d (page %ls). They are not removed now. Check those places and mark them again if needed.") \
    X(R_W_LOST0, L"문서가 바뀌어 찾을 수 없게 된 가림 표시가 %d개 있습니다. 지금은 지워지지 않습니다. 확인하고 필요하면 다시 표시하세요.", L"Marks lost because the document changed: %d. They are not removed now. Check and mark them again if needed.") \
    X(R_W_LIST_OLD, L"찾은 뒤에 문서가 바뀌었습니다. 적용하거나 [찾기]를 누르면 다시 찾습니다. 그때까지 쪽 위에는 표시하지 않습니다.", L"The document changed after the search. Apply or Find searches again. Until then nothing is shown on the pages.") \
    X(R_N_LOST, L"문서가 바뀌어 가림 표시 %d개를 찾을 수 없습니다. 개인정보 창에서 확인하세요.", L"Marks lost because the document changed: %d. See the panel.") \
    X(R_N_AGAIN, L"문서가 바뀌어 가릴 곳을 다시 찾고 있습니다…", L"The document changed: finding the places again…") \
    X(R_N_CHANGED, L"문서가 바뀌어 목록을 다시 만들었습니다. 목록을 확인하고 [적용]을 다시 누르세요.", L"The document changed and the list was made again. Check it, then press Apply again.") \
    X(R_C_LOST, L"문서가 바뀌어 찾을 수 없게 된 가림 표시 %d개는 지워지지 않습니다.", L"Marks lost because the document changed, which will not be removed: %d.") \
    X(R_SCANNING_BTN, L"찾는 중…", L"Scanning…") \
    X(R_SFX_REDACTED, L"_가림", L"_redacted") X(R_SFX_REPORT, L".가림보고서.txt", L".redaction-report.txt") \
    X(R_N_LISTFULL, L"설정의 목록에 자리가 없어 넣지 못했습니다: %ls. 이번에만 체크를 풀었습니다. 설정 ▸ 가림에서 목록을 줄이세요.", L"No room in the list of the settings: %ls. It is unticked this time only. Shorten the list in Settings, Redaction.") \
    X(R_N_TOOLONG, L"이름이 너무 깁니다. 64바이트 이내로 입력하세요.", L"The name is too long.") \
    X(R_N_SAVED, L"저장했습니다: %ls", L"Saved: %ls") \
    X(R_C_TITLE, L"가림 적용 확인", L"Confirm redaction") X(R_C_TITLE_SAN, L"공유용 정리 확인", L"Confirm sanitising") \
    X(R_C_BODY, L"%ls%ls 영구히 지웁니다.", L"%ls%ls will be removed permanently.") X(R_C_BODY_SAN, L"쪽 안의 글자는 지우지 않고 문서 정보를 정리합니다: %ls", L"Page text stays; the file is cleaned for sharing: %ls") \
    X(R_C_JOIN, L", ", L", ") \
    X(R_U_RRN, L"주민등록번호 %d개", L"%d resident numbers") X(R_U_PHONE, L"전화번호 %d개", L"%d phone numbers") X(R_U_NAME, L"이름 %d개", L"%d names") \
    X(R_U_OTHER, L"기타 %d개", L"%d other items") X(R_U_NONPAGE, L"문서 정보 %d개", L"%d document items") X(R_U_AREA, L"직접 지정한 영역 %d개", L"%d marked areas") \
    X(R_U_RASTER, L"이미지로 바꿀 쪽 %d개", L"%d pages as images") X(R_U_NONE, L"지울 항목 없음", L"nothing selected") \
    X(R_C_TARGET, L"새 파일로 저장합니다:", L"Save as a new file:") \
    X(R_C_PROFILE, L"공유용 정리:", L"Sanitise:") \
    X(R_P_SHARE, L"공유용 (작성자·XMP·첨부·스크립트 등 제거)", L"Share (author, XMP, attachments, scripts)") X(R_P_FULL, L"전체 (모든 문서 정보·주석·책갈피·양식)", L"Full (all info, comments, bookmarks, forms)") \
    X(R_P_HITS, L"선택한 항목만", L"Selected items only") \
    X(R_C_REPORT, L"보고서 파일 남기기", L"Write a report file") \
    X(R_C_STOP, L"가림한 파일이 아직 저장되지 않았습니다. 지금 계속하면 그 파일이 만들어지지 않을 수 있고, 표시한 영역과 저장하지 않은 변경 사항이 사라집니다. 계속할까요?", \
      L"The redacted file has not been saved yet. If you continue now, it may not be written, and the marks and any unsaved changes are lost. Continue?") \
    X(R_C_OVER, L"원본 덮어쓰기", L"Overwrite the original") \
    X(R_C_OVERWARN, L"원본을 덮어쓰면 지운 내용을 되돌릴 수 없고 백업도 남기지 않습니다. 계속할까요?", L"Overwriting is irreversible and keeps no backup.") \
    X(R_C_SCANWARN, L"%ls쪽은 스캔이나 그림이라 글자를 아직 찾지 못했습니다. [글자 인식]을 누르면 모두 읽어서 찾습니다. 읽지 않으려면 영역을 직접 지정하세요.", L"Not searched yet: page %ls (a scan or a picture). Press Read text to read and search them all, or mark areas by hand.") \
    X(R_C_OCRWARN, L"%ls쪽의 스캔이나 그림은 글자 인식으로 읽어서 찾았습니다. 흐리거나 도장에 덮인 글자는 놓칠 수 있습니다. 표시한 자리와 나머지를 눈으로 직접 확인하세요.", L"Read by text recognition: page %ls (a scan or a picture). Text that is faint or under a stamp can be missed. Check the marks and the rest of each page by eye.") \
    X(R_C_PICWARN, L"그림 위의 가림 상자는 글자 수보다 조금 더 넓게 덮일 수 있습니다. 옆 글자가 함께 가려져도 안전한 쪽입니다.", L"A mask on a picture may cover a little more than the characters. It errs on the side of hiding too much.") \
    X(R_C_LAYERWARN, L"스캔 쪽의 보이지 않는 글자 층은 가림 영역에 닿은 낱말 전체가 지워집니다. 영역보다 넓게 지워질 수 있습니다.", L"On a scanned page the hidden text layer loses every word that a marked area touches, so more than the area itself may go.") \
    X(R_C_PICNOTE, L"가림 영역에 닿은 보이지 않는 글자 층의 낱말 %d개를 통째로 지웠습니다.", L"%d words of the hidden text layer that a marked area touched were removed whole.") \
    X(R_C_PICNOTE_W, L"보이지 않는 글자 층: 낱말 %d개를 통째로 지움", L"Hidden text layer: %d words removed whole") \
    X(R_B_REFNO, L"참고번호 가능", L"Ref. no.?") X(R_B_MISREAD, L"글자 불확실", L"Unclear digits") \
    X(R_N_PICTURE, L"%ls쪽은 대부분 그림입니다. 그림 속 글자는 찾지 못했을 수 있으니 [글자 인식]을 누르세요.", L"Page %ls is mostly a picture. Text inside it may be missed: press Read text.") \
    X(R_C_PICWARN2, L"%ls쪽에는 그림이 있습니다. 그림 속 글자는 아직 찾지 못했습니다. [글자 인식]을 누르면 함께 읽어서 찾습니다.", L"There is a picture on page %ls. Text inside it has not been searched yet. Press Read text to read and search it too.") \
    X(R_N_STOPNAME, L"앞으로 찾지 않을 이름에 넣었습니다: %ls (설정 ▸ 가림 ▸ 항상 제외할 이름에서 뺄 수 있습니다)", L"This name is skipped from now on: %ls (undo in Settings, Redaction, Names to always skip)") \
    X(R_N_STOPNAME_NONE, L"이름 항목에서만 \u201C항상 제외\u201D를 쓸 수 있습니다.", L"\u201CAlways skip\u201D works on a name item only.") \
    X(R_N_LATIN_AUTO, L"영문 표기를 자동으로 채웠습니다. 고칠 수 있습니다.", L"The Latin spelling was filled in. You can change it.") \
    X(R_V_FIX_OCR, L"그림에서 다시 읽어 표시 추가", L"read the picture again and mark") \
    X(R_C_UNDO, L"저장하기 전에는 Ctrl+Z로 되돌릴 수 있습니다. 저장한 파일에는 지운 내용이 남지 않습니다.", L"Ctrl+Z undoes this until it is saved. The saved file keeps nothing that was removed.") \
    X(R_C_OK, L"가림 적용 후 저장", L"Apply and save") X(R_C_OK_SAN, L"정리 후 저장", L"Sanitise and save") X(R_C_CANCEL, L"취소", L"Cancel") \
    X(R_V_TITLE, L"검증 결과", L"Verification result") \
    X(R_V_PASS, L"검증 완료: 남은 항목 0개", L"Verified: nothing remains") X(R_V_PASS2, L"본문·주석·양식·책갈피·문서 정보를 확인했습니다.", L"Page text, comments, forms, bookmarks and document information were checked.") \
    X(R_V_KEPT, L"(의도적으로 남긴 항목 %d개)", L"(%d kept by choice)") \
    X(R_V_FAIL, L"검증 실패: %d곳 남음. 저장하지 않았습니다.", L"Verification failed: %d remaining. Not saved.") \
    X(R_V_FIXALL, L"남은 항목 모두 표시하고 다시 적용", L"Mark all remaining and re-apply") X(R_V_CLOSE, L"닫기", L"Close") \
    X(R_V_NONE, L"검증하지 않았습니다: 가림 표시 없이 공유용 정리만 한 저장입니다.", L"Not verified: this save only sanitised the file, with no redaction marks.") \
    X(R_V_NONE2, L"파일은 저장했습니다. 검증은 가림 표시가 있을 때만 합니다. 정리한 내용은 [파일 검증]이나 다른 방법으로 확인하세요.", L"The file was saved. Verification needs redaction marks; check what was cleaned by other means.") \
    X(R_V_UNREL2, L"파일은 저장했습니다. 글자 정보를 믿을 수 없는 쪽은 글자로 확인하지 못했습니다. 목록의 쪽을 눈으로 직접 보고 지워졌는지 확인하세요.", L"The file was saved. A page whose text cannot be trusted was not verified by its text: look at the pages listed and check by eye that nothing is left.") \
    X(R_V_PICS2, L"파일은 저장했습니다. 스캔이나 사진에서는 흐리거나 도장에 덮인 글자를 놓칠 수 있습니다. 저장한 파일을 처음부터 끝까지 넘겨 보고, 남은 것이 있으면 가림 표시를 추가해 다시 저장하세요.", L"The file was saved. In a scan or a picture, text that is faint or under a stamp can be missed. Page through the saved file from start to end; if something is left, mark it and save again.") \
    X(R_V_POSS2, L"파일은 저장했습니다. 아래 목록의 자리에 번호처럼 보이는 글자가 남아 있습니다. 지워야 하면 가림 표시를 추가해 다시 저장하세요.", L"The file was saved. What looks like a number is still at the places listed below. If it has to go, mark it and save again.") \
    X(R_V_OLDBAK, L"백업 폴더에 이 파일의 이전 백업이 %d개 남아 있습니다(%ls). 가리기 전 내용이 그대로 들어 있습니다. 원본이 다시 필요하지 않으면 지우세요. 다른 폴더에 있던 같은 이름의 파일이 섞여 있을 수 있습니다.", \
      L"Earlier copies of this file in the backup folder: %d (%ls). They still hold everything that was removed. Delete them if you will not need the original again. A file of the same name from another folder may be among them.") \
    X(R_V_OLDBAK_ONLY, L"원본을 덮어썼으므로 이 백업이 원본의 마지막 사본일 수 있습니다.", L"The original was overwritten, so these may be the last copies of it.") \
    X(R_V_OLDBAK_DEL, L"이전 백업 지우기", L"Delete earlier copies") X(R_V_OLDBAK_DONE, L"이전 백업 %d개를 지웠습니다.", L"Earlier copies deleted: %d.") \
    X(R_V_OLDBAK_LEFT, L"이전 백업 %d개를 지웠고 %d개는 지우지 못했습니다. 그 파일을 쓰는 다른 프로그램을 닫고 다시 누르세요.", L"Earlier copies deleted: %d. Not deleted: %d. Close any program that uses them and press the button again.") \
    X(R_V_BADREPORT, L"검증 결과를 읽지 못했습니다. 파일은 저장하지 않았거나 확인되지 않았습니다.", L"The verification result could not be read.") \
    X(R_V_NONPAGE, L"쪽 밖(주석·책갈피·문서 정보·첨부)에 남은 항목은 표시로 지울 수 없습니다. 공유용 정리를 \u201C전체\u201D로 하고 다시 적용하세요.", L"Items left outside the pages cannot be marked. Apply again with the sanitise level set to Full.") \
    X(R_V_C1, L"가림 영역에 글자 없음", L"No text inside the marks") X(R_V_C2, L"본문에 지운 글자 없음", L"Removed text gone from the pages") \
    X(R_V_C3, L"주석·책갈피·문서 정보에 지운 글자 없음", L"Removed text gone from comments, bookmarks, properties") X(R_V_C4, L"가림 영역이 검게 칠해짐", L"The marked areas are black") \
    X(R_V_C5, L"가림 영역 아래에 다른 내용 없음", L"Nothing else under the marks") X(R_V_C6, L"같은 그림을 쓰는 다른 쪽", L"Other pages that draw the same picture") \
    X(R_V_C7, L"썸네일·구조 정보·이전 판 정리", L"Thumbnails, tags and earlier revisions gone") X(R_V_C8, L"파일 원시 데이터 검색", L"Raw search of the file") \
    X(R_V_C9, L"파일이 온전함", L"The file is sound") X(R_V_C10, L"이미지 글자 인식", L"Text recognition in images") X(R_V_C11, L"두 번째 검색(놓친 번호)", L"Second search for missed numbers") \
    X(R_V_ST_NOTRUN, L"해당 없음", L"not needed") X(R_V_ST_CANNOT, L"확인 못 함", L"could not check") \
    X(R_V_OPENSUM, L"SumatraPDF에서 열기", L"Open in SumatraPDF") X(R_V_SAVED, L"저장한 파일: %ls", L"Saved file: %ls") X(R_V_REPORT, L"보고서 파일: %ls", L"Report file: %ls") X(R_V_WARN, L"적용 중 알림", L"Notes from the apply") X(R_V_CHECKS, L"검사", L"Checks") X(R_V_REMAIN, L"남은 항목", L"Remaining") \
    X(R_V_ROW, L"%d쪽 %ls", L"p. %d %ls") X(R_V_FIX_MARK, L"표시 추가", L"add a mark") X(R_V_FIX_RASTER, L"이 쪽 이미지로 가림", L"redact the page as an image") X(R_V_FIX_VECTOR, L"닿은 선까지 지우기", L"remove touching lines") \
    X(R_V_ST_PASS, L"통과", L"pass") X(R_V_ST_WARN, L"주의", L"warning") X(R_V_ST_FAIL, L"실패", L"fail") \
    X(R_V_MORE, L"✖ 외 %d곳이 더 남아 있습니다.", L"✖ and %d more places.") \
    X(R_V_MARKED_N, L"남은 항목 %d곳에 표시를 넣었습니다. 다시 적용합니다.", L"%d remaining places were marked. Applying again.") \
    X(R_V_NOMARKS, L"표시할 위치가 없는 항목입니다. 영역을 직접 지정하세요.", L"These items have no place to mark. Mark areas by hand.") \
    X(R_OCR, L"글자 인식", L"Read text") \
    X(R_OCR_STOP, L"그만 읽기", L"Stop") \
    X(R_PAGES_MORE, L" 외 %d", L" and %d more") \
    X(R_N_OCR_SHORT, L"스캔한 쪽의 글자를 읽는 중… (Esc: 그만 읽기)", L"Reading the scanned pages… (Esc stops)") \
    X(R_N_OCR_BUSY, L"글자를 읽는 중… %d / %d쪽 (Esc: 그만 읽기)", L"Reading text… %d of %d pages (Esc stops)") \
    X(R_N_OCR_WAIT, L"스캔한 쪽을 읽고 있습니다. 다 읽은 뒤에 적용하거나 [그만 읽기]를 누르세요.", L"The scanned pages are being read. Apply when that is done, or press Stop.") \
    X(R_N_OCR_DONE, L"스캔한 쪽 %d개를 %d초에 읽었습니다. 찾은 항목에는 \u201COCR 기준\u201D 표시가 붙습니다.", L"%d scanned pages read in %d s. Items found there are marked \u201COCR pos.\u201D.") \
    X(R_N_OCR_STOPPED, L"글자 인식을 멈췄습니다. 읽은 쪽: %d개.", L"Text recognition stopped. Pages read: %d.") \
    X(R_N_OCR_CHANGED, L"문서가 바뀌어 글자 인식을 멈췄습니다. [글자 인식]을 다시 누르세요.", L"The document changed, so reading stopped. Press Read text again.") \
    X(R_N_OCR_NONE, L"스캔이나 그림으로 된 쪽이 없습니다.", L"No page is a scan or a picture.") \
    X(R_C_OCRHARD, L"특히 %ls쪽에는 알아보기 어려운 글자가 있습니다. 꼼꼼히 확인하세요.", L"Hard to read in places: page %ls. Check these with care.") \
    X(R_C_OCRFAIL, L"%ls쪽은 글자 인식으로 읽지 못했습니다. 영역을 직접 지정하세요.", L"Could not be read by text recognition: page %ls. Mark areas by hand.")
