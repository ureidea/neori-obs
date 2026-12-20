Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
Name "neori"
VIProductVersion "${NEORI_VERSION}.0"
VIAddVersionKey "ProductName" "neori"
VIAddVersionKey "FileVersion" "${NEORI_VERSION}"
VIAddVersionKey "FileDescription" "neori 一括セットアップ"
VIAddVersionKey "LegalCopyright" "Copyright © 2026 Ureidea"
OutFile "${ROOT}/neori-setup.exe"
RequestExecutionLevel admin
SetCompress off
!define MUI_WELCOMEPAGE_TEXT "音声エンジンと OBS 用プラグインをまとめてインストールします。$\r$\n$\r$\nOBS と Chrome、音声エンジンを終了してください。Chrome 拡張機能はタブを選ぶ場合のみ別途追加してください。"
!define MUI_FINISHPAGE_TEXT "OBS の「ドック」から neori を開き、「入力」でマイクと伴奏を選んでください。"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_LANGUAGE "Japanese"
Function .onInit
  ${IfNot} ${RunningX64}
    Abort
  ${EndIf}
FunctionEnd
!macro Install part
  ClearErrors
  ExecWait '"$PLUGINSDIR\neori-${part}-setup.exe" /S' $0
  IfErrors failed
  StrCmp $0 0 +2
    Goto failed
!macroend
Section "neori"
  InitPluginsDir
  SetOutPath "$PLUGINSDIR"
  File "${ROOT}/neori-engine-setup.exe"
  File "${ROOT}/neori-plugin-setup.exe"
  StrCpy $1 "音声エンジン"
  !insertmacro Install engine
  StrCpy $1 "OBS 用プラグイン（音声エンジンは導入済み）"
  !insertmacro Install plugin
  Goto done
  failed:
    SetErrorLevel 2
    MessageBox MB_OK|MB_ICONSTOP "$1 を更新できませんでした。OBS と Chrome を閉じ、空き領域を確認してこのセットアップを再実行してください。" /SD IDOK
    Abort
  done:
SectionEnd
