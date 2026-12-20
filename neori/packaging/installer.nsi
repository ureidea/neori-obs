Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "${ROOT}/${COMPONENT}.nsh"
!include "legacy.nsh"
!if "${COMPONENT}" == "engine"
  !define TITLE "neori Audio Engine"
  !define TAG "engine"
  !define KEY "Software\neori\AudioEngine"
  !define VALUE "Executable"
  !define ENTRY "neori-engine.exe"
  !define REMOVE "Software\Microsoft\Windows\CurrentVersion\Uninstall\neori-engine"
  !define DEST "$PROGRAMFILES64\neori\Audio Engine"
!else
  !define TITLE "neori for OBS"
  !define TAG "plugin"
  !define KEY "Software\Google\Chrome\NativeMessagingHosts\app.neori.audio"
  !define VALUE ""
  !define ENTRY "data\app.neori.audio.json"
  !define REMOVE "Software\Microsoft\Windows\CurrentVersion\Uninstall\neori"
  !define DEST "$APPDATA\obs-studio\plugins\neori"
!endif
Name "${TITLE}"
VIProductVersion "${NEORI_VERSION}.0"
VIAddVersionKey "ProductName" "${TITLE}"
VIAddVersionKey "FileVersion" "${NEORI_VERSION}"
VIAddVersionKey "FileDescription" "${TITLE} セットアップ"
VIAddVersionKey "LegalCopyright" "Copyright © 2026 Ureidea"
OutFile "${ROOT}/neori-${TAG}-setup.exe"
RequestExecutionLevel admin
SetCompressor /SOLID lzma
SetOverwrite on
!define MUI_WELCOMEPAGE_TEXT "${TITLE} をインストールします。OBS、Chrome と音声エンジンを終了してから次へ進んでください。"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Japanese"

!macro Init prefix
Function ${prefix}.onInit
  ${IfNot} ${RunningX64}
    Abort
  ${EndIf}
  SetRegView 64
  SetShellVarContext all
  StrCpy $INSTDIR "${DEST}"
FunctionEnd
!macroend
!insertmacro Init ""
!insertmacro Init "un"

!macro Check relative
  ${If} ${FileExists} "$INSTDIR\${relative}.neori-old"
    Goto locked
  ${EndIf}
  ${If} ${FileExists} "$INSTDIR\${relative}"
    ClearErrors
    FileOpen $0 "$INSTDIR\${relative}" a
    IfErrors locked
    FileClose $0
  ${EndIf}
!macroend
!macro CheckStage relative
  IfFileExists "$INSTDIR\${relative}.neori-new" locked
!macroend
!macro Make relative
  CreateDirectory "$INSTDIR\${relative}"
  IfErrors locked
!macroend
!macro Stage relative
  ClearErrors
  !if "${relative}" == "uninstall.exe"
    WriteUninstaller "$INSTDIR\uninstall.exe.neori-new"
  !else
    File "/oname=$INSTDIR\${relative}.neori-new" "${ROOT}/${COMPONENT}/${relative}"
  !endif
  IfErrors cleanup
!macroend
!macro Unstage relative
  Delete "$INSTDIR\${relative}.neori-new"
!macroend
!macro Install relative
  ClearErrors
  ${If} ${FileExists} "$INSTDIR\${relative}"
    Rename "$INSTDIR\${relative}" "$INSTDIR\${relative}.neori-old"
    IfErrors rollback
  ${EndIf}
  Push "${relative}"
  Rename "$INSTDIR\${relative}.neori-new" "$INSTDIR\${relative}"
  IfErrors rollback
!macroend
!macro DeleteFile relative
  Delete "$INSTDIR\${relative}"
!macroend
!macro DeleteDir relative
  RMDir "$INSTDIR\${relative}"
!macroend

Section "Install"
  !insertmacro Files Check
  !if "${COMPONENT}" == "neori"
    !insertmacro Check "data\node.exe"
  !endif
  ClearErrors
  SetOutPath "$INSTDIR"
  IfErrors locked
  !insertmacro Directories Make
  !insertmacro Files CheckStage
  !insertmacro Files Stage
  ReadRegStr $3 HKLM "${KEY}" "${VALUE}"
  ReadRegStr $4 HKLM "${REMOVE}" "DisplayVersion"
  ReadRegStr $5 HKLM "${REMOVE}" "DisplayName"
  ReadRegStr $6 HKLM "${REMOVE}" "UninstallString"
  Push ""
  !insertmacro Files Install
  ClearErrors
  WriteRegStr HKLM "${KEY}" "${VALUE}" "$INSTDIR\${ENTRY}"
  WriteRegStr HKLM "${REMOVE}" "DisplayName" "${TITLE}"
  WriteRegStr HKLM "${REMOVE}" "DisplayVersion" "${NEORI_VERSION}"
  WriteRegStr HKLM "${REMOVE}" "UninstallString" '$\"$INSTDIR\uninstall.exe$\"'
  IfErrors registration
  commit:
    Pop $1
    StrCmp $1 "" done
    Delete "$INSTDIR\$1.neori-old"
    Goto commit
  registration:
    ${If} $3 == ""
      DeleteRegValue HKLM "${KEY}" "${VALUE}"
    ${Else}
      WriteRegStr HKLM "${KEY}" "${VALUE}" "$3"
    ${EndIf}
    ${If} $6 == ""
      DeleteRegValue HKLM "${REMOVE}" "DisplayName"
      DeleteRegValue HKLM "${REMOVE}" "DisplayVersion"
      DeleteRegValue HKLM "${REMOVE}" "UninstallString"
    ${Else}
      WriteRegStr HKLM "${REMOVE}" "DisplayVersion" "$4"
      WriteRegStr HKLM "${REMOVE}" "DisplayName" "$5"
      WriteRegStr HKLM "${REMOVE}" "UninstallString" "$6"
    ${EndIf}
  rollback:
    Pop $1
    StrCmp $1 "" cleanup
    Delete "$INSTDIR\$1"
    IfFileExists "$INSTDIR\$1.neori-old" 0 +2
      Rename "$INSTDIR\$1.neori-old" "$INSTDIR\$1"
    Goto rollback
  cleanup:
    !insertmacro Files Unstage
  locked:
    SetErrorLevel 2
    MessageBox MB_OK|MB_ICONSTOP "更新できません。OBS と Chrome を閉じ、空き領域とアクセス権を確認して再実行してください。" /SD IDOK
    Abort
  done:
    !if "${COMPONENT}" == "neori"
      StrCpy $1 "$4" 4
      ${If} $1 == "0.2."
      ${AndIf} $6 == '$\"$INSTDIR\uninstall.exe$\"'
        !insertmacro RetireLegacy
      ${EndIf}
    !endif
    SetErrorLevel 0
SectionEnd

Section "Uninstall"
  !insertmacro Files Check
  ReadRegStr $0 HKLM "${KEY}" "${VALUE}"
  ${If} $0 == "$INSTDIR\${ENTRY}"
    DeleteRegValue HKLM "${KEY}" "${VALUE}"
    DeleteRegKey /ifempty HKLM "${KEY}"
  ${EndIf}
  ReadRegStr $0 HKLM "${REMOVE}" "UninstallString"
  ${If} $0 == '$\"$INSTDIR\uninstall.exe$\"'
    DeleteRegKey HKLM "${REMOVE}"
  ${EndIf}
  SetOutPath "$TEMP"
  !insertmacro Files DeleteFile
  !insertmacro Directories DeleteDir
  RMDir "$INSTDIR"
  Goto done
  locked:
    SetErrorLevel 2
    MessageBox MB_OK|MB_ICONSTOP "OBS と Chrome、音声エンジンを終了してから再実行してください。" /SD IDOK
    Abort
  done:
SectionEnd
