; meok.nsi: the per-user installer of Meok (design 10.1, WP-4.1). Built by tools/mkdist.py with the toolchain's makensis.exe:
;
;   makensis /V4 /INPUTCHARSET UTF8 /DVERSION=<x.y.z> /DSTAGE=<folder of the files to ship> /DOUTFILE=<installer> installer\meok.nsi
;
; STAGE holds Meok.exe, meok-cli.exe (the console forwarder meok-stub.exe under that name, decision 0017), README-ko.txt, shortcuts-ko.html (the shortcut card, decision 0025), LICENSES\ and licfiles.nsh (the generated list of
; the licence files: macros LicInstall and LicUninstall, one File and one Delete per file).
;
; What it writes: files under the install folder, a Start menu shortcut (and a desktop one if ticked), and keys under HKEY_CURRENT_USER only. What it does not do: no HKLM, no
; PATH change, no service, no scheduled task, no run-at-login, no network, and it never changes the default PDF program (it adds Meok to the "Open with" list). Everything the
; install section writes is removed by the uninstall section; tests/suites/t_inst.py checks that, on this script and on the installer as compiled.
;
; 1.0.3, for updates (winget runs `Meok-Setup-<ver>.exe /S`; tests/update_check.py checks this part on Windows):
;   - While a program of Meok is running nothing is changed. The window asks the user to close it; a silent run ends with exit code 3. Meok is never closed from here: it may hold unsaved work.
;   - An installation over an earlier one keeps its choices: no right-click entry comes back that the user had declined.
Unicode true
ManifestDPIAware true
RequestExecutionLevel user
SetCompressor /SOLID lzma
SetDateSave off
SetOverwrite on
AllowSkipFiles off                 ; 1.0.3: a file that cannot be written stops the installation. A silent one went on without it and still recorded the new version
CRCCheck on

!ifndef VERSION
  !error "give /DVERSION=<x.y.z>"
!endif
!ifndef STAGE
  !error "give /DSTAGE=<folder of the files to ship>"
!endif
!ifndef OUTFILE
  !define OUTFILE "Meok-Setup-${VERSION}.exe"
!endif

Name "Meok"
OutFile "${OUTFILE}"
InstallDir "$LOCALAPPDATA\Programs\Meok"
InstallDirRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Meok" "InstallLocation"
BrandingText "Meok ${VERSION}"
ShowInstDetails show
ShowUninstDetails show

VIProductVersion "${VERSION}.0"

!include "MUI2.nsh"
!include "nsDialogs.nsh"
!include "LogicLib.nsh"
!include "FileFunc.nsh"
!include "${STAGE}\licfiles.nsh"

!insertmacro GetParameters
!insertmacro GetOptions
!insertmacro un.GetParameters
!insertmacro un.GetOptions

Var Dialog
Var CkDesktop
Var CkContext
Var CkBridge
Var DoDesktop
Var DoContext
Var DoBridge
Var CkBackups
Var CkSettings
Var DelBackups
Var DelSettings
Var InUse
Var Upgrade

!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\Meok"
!define APPPATH_KEY "Software\Microsoft\Windows\CurrentVersion\App Paths\Meok.exe"
!define APPS_KEY "Software\Classes\Applications\Meok.exe"
!define PROGID_KEY "Software\Classes\Meok.Document"
!define OPENWITH_KEY "Software\Classes\.pdf\OpenWithProgids"
!define CONTEXT_KEY "Software\Classes\SystemFileAssociations\.pdf\shell\MeokEdit"
!define EXIT_IN_USE 3

; ---------------------------------------------------------------------------------------------------------------------------------- pages
Page custom OptionsShow OptionsLeave
!insertmacro MUI_PAGE_INSTFILES

UninstPage custom un.OptionsShow un.OptionsLeave
!insertmacro MUI_UNPAGE_INSTFILES

; ---------------------------------------------------------------------------------------------------------------------------------- strings
!insertmacro MUI_LANGUAGE "Korean"
!insertmacro MUI_LANGUAGE "English"

VIAddVersionKey /LANG=${LANG_KOREAN} "ProductName" "Meok"
VIAddVersionKey /LANG=${LANG_KOREAN} "FileDescription" "Meok 설치 프로그램"
VIAddVersionKey /LANG=${LANG_KOREAN} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_KOREAN} "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_KOREAN} "LegalCopyright" "Copyright (C) 2026 the Meok author. MuPDF: Copyright (C) 2006-2026 Artifex Software, Inc. AGPL-3.0-or-later."
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductName" "Meok"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileDescription" "Meok installer"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "LegalCopyright" "Copyright (C) 2026 the Meok author. MuPDF: Copyright (C) 2006-2026 Artifex Software, Inc. AGPL-3.0-or-later."

LangString OPT_TITLE ${LANG_KOREAN} "설치 옵션"
LangString OPT_TITLE ${LANG_ENGLISH} "Installation options"
LangString OPT_SUB ${LANG_KOREAN} "필요한 것만 고르세요. 기본 PDF 프로그램은 바뀌지 않습니다."
LangString OPT_SUB ${LANG_ENGLISH} "Choose what you need. The default PDF program is not changed."
LangString OPT_DESKTOP ${LANG_KOREAN} "바탕 화면 아이콘"
LangString OPT_DESKTOP ${LANG_ENGLISH} "Desktop icon"
LangString OPT_CONTEXT ${LANG_KOREAN} "오른쪽 클릭 메뉴에 $\"Meok으로 편집$\""
LangString OPT_CONTEXT ${LANG_ENGLISH} "Add $\"Meok으로 편집$\" (edit with Meok) to the right-click menu"
LangString OPT_BRIDGE ${LANG_KOREAN} "SumatraPDF에서 Ctrl+E로 열기 설정"
LangString OPT_BRIDGE ${LANG_ENGLISH} "Set up Ctrl+E in SumatraPDF to open Meok"
LangString IN_USE ${LANG_KOREAN} "Meok이 실행 중입니다. 작업을 저장하고 Meok 창을 모두 닫은 다음 [다시 시도]를 누르세요.$\r$\n$\r$\n[취소]를 누르면 아무것도 바꾸지 않고 끝냅니다."
LangString IN_USE ${LANG_ENGLISH} "Meok is running. Save your work, close every Meok window, and then choose Retry.$\r$\n$\r$\nCancel ends without changing anything."
LangString BRIDGE_OK ${LANG_KOREAN} "SumatraPDF 설정에 Meok 항목을 넣었거나 이미 있습니다. SumatraPDF에서 Ctrl+E를 누르면 Meok이 열립니다."
LangString BRIDGE_OK ${LANG_ENGLISH} "Meok's entry is in SumatraPDF's settings. Ctrl+E in SumatraPDF now opens Meok."
LangString BRIDGE_FAIL ${LANG_KOREAN} "SumatraPDF의 설정 파일을 자동으로 바꾸지 못했습니다. 아무것도 바꾸지 않았습니다.$\r$\n$\r$\n직접 하려면: SumatraPDF에서 설정 > 고급 옵션을 열고, ExternalViewers 부분을 아래 내용으로 바꿔 저장하세요.$\r$\n$\r$\nExternalViewers [$\r$\n$\t[$\r$\n$\t$\tCommandLine = $\"$INSTDIR\Meok.exe$\" --from-sumatra --page %p $\"%1$\"$\r$\n$\t$\tName = Meok으로 편집(&E)$\r$\n$\t$\tFilter = *.pdf$\r$\n$\t$\tKey = Ctrl + e$\r$\n$\t]$\r$\n]"
LangString BRIDGE_FAIL ${LANG_ENGLISH} "SumatraPDF's settings file could not be changed automatically. Nothing was changed.$\r$\n$\r$\nTo do it by hand: in SumatraPDF open Settings > Advanced Options, replace the ExternalViewers block with the text below and save.$\r$\n$\r$\nExternalViewers [$\r$\n$\t[$\r$\n$\t$\tCommandLine = $\"$INSTDIR\Meok.exe$\" --from-sumatra --page %p $\"%1$\"$\r$\n$\t$\tName = Meok으로 편집(&E)$\r$\n$\t$\tFilter = *.pdf$\r$\n$\t$\tKey = Ctrl + e$\r$\n$\t]$\r$\n]"
LangString UNOPT_TITLE ${LANG_KOREAN} "삭제 옵션"
LangString UNOPT_TITLE ${LANG_ENGLISH} "Uninstall options"
LangString UNOPT_SUB ${LANG_KOREAN} "Meok을 지우면서 함께 지울 것을 고르세요."
LangString UNOPT_SUB ${LANG_ENGLISH} "Choose what is removed together with Meok."
LangString UNOPT_BACKUPS ${LANG_KOREAN} "백업·복구 파일 삭제 (복구 파일에는 저장하지 않은 작업이 있을 수 있음)"
LangString UNOPT_BACKUPS ${LANG_ENGLISH} "Delete backup and recovery files (recovery files may hold unsaved work)"
LangString UNOPT_BACKUPS_NOTE ${LANG_KOREAN} "기본으로 남깁니다. 백업에는 문서의 사본이 들어 있습니다. 지우려면 체크하세요."
LangString UNOPT_BACKUPS_NOTE ${LANG_ENGLISH} "They are kept by default. Backups hold copies of documents. Tick the box to delete them."
LangString UNOPT_SETTINGS ${LANG_KOREAN} "설정·기록 삭제"
LangString UNOPT_SETTINGS ${LANG_ENGLISH} "Delete settings and history"
LangString UNOPT_SETTINGS_NOTE ${LANG_KOREAN} "다시 설치할 때 설정과 최근 문서 기록을 이어서 쓰려면 그대로 두세요."
LangString UNOPT_SETTINGS_NOTE ${LANG_ENGLISH} "Leave it unticked to keep your settings and recent files for a later install."
LangString UN_BRIDGE_ASK ${LANG_KOREAN} "SumatraPDF 설정에 Meok이 넣은 항목(Ctrl+E)이 있습니다. 지금 지울까요?"
LangString UN_BRIDGE_ASK ${LANG_ENGLISH} "SumatraPDF's settings hold the entry (Ctrl+E) that Meok added. Remove it now?"
LangString UN_BRIDGE_FAIL ${LANG_KOREAN} "SumatraPDF 설정에서 항목을 지우지 못했습니다. 아무것도 바꾸지 않았습니다. SumatraPDF의 설정 > 고급 옵션에서 ExternalViewers 안의 Meok 항목을 직접 지울 수 있습니다."
LangString UN_BRIDGE_FAIL ${LANG_ENGLISH} "The entry could not be removed from SumatraPDF's settings. Nothing was changed. You can delete the Meok entry inside ExternalViewers yourself under Settings > Advanced Options in SumatraPDF."

; Goes on when no program of Meok runs from the install folder. Windows does not let a program file be opened for writing while the program runs.
!macro WaitUntilClosed un
Function ${un}WaitUntilClosed
  again:
  StrCpy $InUse 0
  ${If} ${FileExists} "$INSTDIR\Meok.exe"
    ClearErrors
    FileOpen $R2 "$INSTDIR\Meok.exe" a
    ${If} ${Errors}
      StrCpy $InUse 1
    ${Else}
      FileClose $R2
    ${EndIf}
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\meok-cli.exe"
    ClearErrors
    FileOpen $R2 "$INSTDIR\meok-cli.exe" a
    ${If} ${Errors}
      StrCpy $InUse 1
    ${Else}
      FileClose $R2
    ${EndIf}
  ${EndIf}
  ${If} $InUse == 1
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "$(IN_USE)" /SD IDCANCEL IDRETRY again
    SetErrorLevel ${EXIT_IN_USE}
    Abort
  ${EndIf}
FunctionEnd
!macroend
!insertmacro WaitUntilClosed ""
!insertmacro WaitUntilClosed "un."

Function .onInit
  StrCpy $DoDesktop 0
  StrCpy $DoContext 1
  StrCpy $DoBridge 0
  StrCpy $Upgrade 0
  ReadRegStr $R1 HKCU "${UNINST_KEY}" "UninstallString"
  ${If} $R1 != ""
    StrCpy $Upgrade 1
    ReadRegStr $R1 HKCU "${CONTEXT_KEY}\command" ""
    ${If} $R1 == ""
      StrCpy $DoContext 0
    ${EndIf}
    ${If} ${FileExists} "$DESKTOP\Meok.lnk"
      StrCpy $DoDesktop 1
    ${EndIf}
  ${EndIf}
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/DESKTOP" $R1
  ${IfNot} ${Errors}
    StrCpy $DoDesktop 1
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/NOCONTEXT" $R1
  ${IfNot} ${Errors}
    StrCpy $DoContext 0
  ${EndIf}
  ClearErrors
  ${GetOptions} $R0 "/BRIDGE" $R1
  ${IfNot} ${Errors}
    StrCpy $DoBridge 1
  ${EndIf}
FunctionEnd

Function OptionsShow
  !insertmacro MUI_HEADER_TEXT "$(OPT_TITLE)" "$(OPT_SUB)"
  nsDialogs::Create 1018
  Pop $Dialog
  ${If} $Dialog == error
    Abort
  ${EndIf}
  ${NSD_CreateCheckbox} 0 8u 100% 12u "$(OPT_DESKTOP)"
  Pop $CkDesktop
  ${NSD_CreateCheckbox} 0 28u 100% 12u "$(OPT_CONTEXT)"
  Pop $CkContext
  ${NSD_CreateCheckbox} 0 48u 100% 12u "$(OPT_BRIDGE)"
  Pop $CkBridge
  ${If} $DoDesktop == 1
    ${NSD_Check} $CkDesktop
  ${EndIf}
  ${If} $DoContext == 1
    ${NSD_Check} $CkContext
  ${EndIf}
  ${If} $DoBridge == 1
    ${NSD_Check} $CkBridge
  ${EndIf}
  nsDialogs::Show
FunctionEnd

Function OptionsLeave
  ${NSD_GetState} $CkDesktop $DoDesktop
  ${NSD_GetState} $CkContext $DoContext
  ${NSD_GetState} $CkBridge $DoBridge
FunctionEnd

; ---------------------------------------------------------------------------------------------------------------------------------- install
Section "Meok" SecMain
  SetShellVarContext current
  Call WaitUntilClosed
  SetOutPath "$INSTDIR"
  File "${STAGE}\Meok.exe"
  File "${STAGE}\meok-cli.exe"
  File "${STAGE}\README-ko.txt"
  File "${STAGE}\shortcuts-ko.html"
  !insertmacro LicInstall
  SetOutPath "$INSTDIR"
  WriteUninstaller "$INSTDIR\uninstall.exe"

  CreateShortcut "$SMPROGRAMS\Meok.lnk" "$INSTDIR\Meok.exe"
  ${If} $DoDesktop == 1
    ${IfNot} ${FileExists} "$DESKTOP\Meok.lnk"                 ; one that is there stays as the user has it
      CreateShortcut "$DESKTOP\Meok.lnk" "$INSTDIR\Meok.exe"
    ${EndIf}
  ${ElseIf} $Upgrade == 1                                      ; the box was ticked, and the user took the tick away
    Delete "$DESKTOP\Meok.lnk"
  ${EndIf}

  ; Add/Remove Programs
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "Meok"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "seohoik"
  WriteRegStr HKCU "${UNINST_KEY}" "URLInfoAbout" "https://github.com/seohoik/Meok"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\Meok.exe"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" "$\"$INSTDIR\uninstall.exe$\""
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" "$\"$INSTDIR\uninstall.exe$\" /S"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  SectionGetSize ${SecMain} $0
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" $0

  ; App Paths
  WriteRegStr HKCU "${APPPATH_KEY}" "" "$INSTDIR\Meok.exe"

  ; "Open with" list: Meok is added to it; the default program is not touched
  WriteRegStr HKCU "${APPS_KEY}" "FriendlyAppName" "Meok"
  WriteRegStr HKCU "${APPS_KEY}\SupportedTypes" ".pdf" ""
  WriteRegStr HKCU "${APPS_KEY}\shell\open\command" "" "$\"$INSTDIR\Meok.exe$\" $\"%1$\""
  WriteRegStr HKCU "${PROGID_KEY}" "" "Meok PDF"
  WriteRegStr HKCU "${PROGID_KEY}\shell\open\command" "" "$\"$INSTDIR\Meok.exe$\" $\"%1$\""
  WriteRegStr HKCU "${OPENWITH_KEY}" "Meok.Document" ""

  ; right-click menu
  ${If} $DoContext == 1
    WriteRegStr HKCU "${CONTEXT_KEY}" "" "Meok으로 편집"
    WriteRegStr HKCU "${CONTEXT_KEY}\command" "" "$\"$INSTDIR\Meok.exe$\" $\"%1$\""
  ${ElseIf} $Upgrade == 1
    DeleteRegKey HKCU "${CONTEXT_KEY}"
  ${EndIf}

  ; Ctrl+E in SumatraPDF (design 10.3): Meok's own helper edits SumatraPDF's settings file, with a backup, and does nothing when the file is not as expected
  ${If} $DoBridge == 1
    nsExec::ExecToLog '"$INSTDIR\meok-cli.exe" sumatra-bridge add --yes'
    Pop $0
    ${If} $0 == 0
      DetailPrint "$(BRIDGE_OK)"
    ${Else}
      DetailPrint "sumatra-bridge add: exit $0"
      ${IfNot} ${Silent}
        MessageBox MB_OK|MB_ICONINFORMATION "$(BRIDGE_FAIL)"
      ${EndIf}
    ${EndIf}
  ${EndIf}
SectionEnd

; ---------------------------------------------------------------------------------------------------------------------------------- uninstall options
Function un.onInit
  ; WP-4.9 (R22): backup\ and recovery\ are kept unless /DELBACKUPS is given (a silent uninstall too: the recovery folder can hold the only copy of unsaved work).
  ; /KEEPBACKUPS, the old switch for this, still works: it keeps them, and wins when both are given.
  StrCpy $DelBackups 0
  StrCpy $DelSettings 0
  ${un.GetParameters} $R0
  ClearErrors
  ${un.GetOptions} $R0 "/DELBACKUPS" $R1
  ${IfNot} ${Errors}
    StrCpy $DelBackups 1
  ${EndIf}
  ClearErrors
  ${un.GetOptions} $R0 "/KEEPBACKUPS" $R1
  ${IfNot} ${Errors}
    StrCpy $DelBackups 0
  ${EndIf}
  ClearErrors
  ${un.GetOptions} $R0 "/DELSETTINGS" $R1
  ${IfNot} ${Errors}
    StrCpy $DelSettings 1
  ${EndIf}
FunctionEnd

Function un.OptionsShow
  !insertmacro MUI_HEADER_TEXT "$(UNOPT_TITLE)" "$(UNOPT_SUB)"
  nsDialogs::Create 1018
  Pop $Dialog
  ${If} $Dialog == error
    Abort
  ${EndIf}
  ${NSD_CreateCheckbox} 0 8u 100% 12u "$(UNOPT_BACKUPS)"
  Pop $CkBackups
  ${NSD_CreateLabel} 12u 22u 95% 12u "$(UNOPT_BACKUPS_NOTE)"
  Pop $R0
  ${NSD_CreateCheckbox} 0 44u 100% 12u "$(UNOPT_SETTINGS)"
  Pop $CkSettings
  ${NSD_CreateLabel} 12u 58u 95% 12u "$(UNOPT_SETTINGS_NOTE)"
  Pop $R0
  ${If} $DelBackups == 1
    ${NSD_Check} $CkBackups
  ${EndIf}
  ${If} $DelSettings == 1
    ${NSD_Check} $CkSettings
  ${EndIf}
  nsDialogs::Show
FunctionEnd

Function un.OptionsLeave
  ${NSD_GetState} $CkBackups $DelBackups
  ${NSD_GetState} $CkSettings $DelSettings
FunctionEnd

; ---------------------------------------------------------------------------------------------------------------------------------- uninstall
Section "Uninstall"
  SetShellVarContext current
  Call un.WaitUntilClosed

  ; the entry that Meok put into SumatraPDF's settings, if it did (the helper checks for its own entry and its backup copy); a silent uninstall leaves SumatraPDF's file alone
  ${IfNot} ${Silent}
    nsExec::ExecToLog '"$INSTDIR\meok-cli.exe" sumatra-bridge check'
    Pop $0
    ${If} $0 == 0
      MessageBox MB_YESNO|MB_ICONQUESTION "$(UN_BRIDGE_ASK)" IDYES +2
      Goto bridge_done
      nsExec::ExecToLog '"$INSTDIR\meok-cli.exe" sumatra-bridge remove --yes'
      Pop $0
      ${If} $0 != 0
        MessageBox MB_OK|MB_ICONEXCLAMATION "$(UN_BRIDGE_FAIL)"
      ${EndIf}
    ${EndIf}
    bridge_done:
  ${EndIf}

  ; what the install section wrote
  Delete "$INSTDIR\Meok.exe"
  Delete "$INSTDIR\meok-cli.exe"
  Delete "$INSTDIR\README-ko.txt"
  Delete "$INSTDIR\shortcuts-ko.html"
  !insertmacro LicUninstall
  Delete "$INSTDIR\uninstall.exe"
  RMDir "$INSTDIR"

  Delete "$SMPROGRAMS\Meok.lnk"
  Delete "$DESKTOP\Meok.lnk"

  DeleteRegKey HKCU "${UNINST_KEY}"
  DeleteRegKey HKCU "${APPPATH_KEY}"
  DeleteRegKey HKCU "${APPS_KEY}"
  DeleteRegKey HKCU "${PROGID_KEY}"
  DeleteRegValue HKCU "${OPENWITH_KEY}" "Meok.Document"
  DeleteRegKey /ifempty HKCU "${OPENWITH_KEY}"
  DeleteRegKey /ifempty HKCU "Software\Classes\.pdf"
  DeleteRegKey HKCU "${CONTEXT_KEY}"
  DeleteRegKey /ifempty HKCU "Software\Classes\SystemFileAssociations\.pdf\shell"
  DeleteRegKey /ifempty HKCU "Software\Classes\SystemFileAssociations\.pdf"

  ; the two boxes: the profile folder is %LOCALAPPDATA%\Meok (settings.ini, history.tsv, session.tsv, meok.log, backup\, recovery\)
  ${If} $DelBackups == 1
    RMDir /r "$LOCALAPPDATA\Meok\backup"
    RMDir /r "$LOCALAPPDATA\Meok\recovery"
  ${EndIf}
  ${If} $DelSettings == 1
    Delete "$LOCALAPPDATA\Meok\settings.ini"
    Delete "$LOCALAPPDATA\Meok\history.tsv"
    Delete "$LOCALAPPDATA\Meok\session.tsv"
    Delete "$LOCALAPPDATA\Meok\meok.log"
  ${EndIf}
  RMDir /r "$LOCALAPPDATA\Meok\index"                         ; 1.2: the index of the folder search holds the text of the user's documents and nothing that cannot be made again: it goes with the program, whatever the boxes say
  RMDir "$LOCALAPPDATA\Meok"
SectionEnd
