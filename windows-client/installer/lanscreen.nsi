; LanScreen Windows 客户端 NSIS 安装脚本
; 输入：windows-client\build\Release\lanscreen.exe（构建产物）+ Qt 运行库（windeployqt 产物）
; 输出：installer\LanScreen-Setup-1.1.0.exe

!define APPNAME "LanScreen Windows Client"
!define COMPANYNAME "LanScreen"
!define APPVERSION "1.1.0"
!define APPGUID "{{8F2A9E4D-6C31-4B7A-9D58-1A2B3C4D5E6F}}"
!define EXENAME "lanscreen.exe"

Name "${APPNAME} ${APPVERSION}"
OutFile "LanScreen-Setup-${APPVERSION}.exe"
InstallDir "$PROGRAMFILES64\LanScreen"
InstallDirRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" "InstallLocation"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "FileFunc.nsh"

!define MUI_ABORTWARNING
!define MUI_ICON "${NSISDIR}\Contrib\Graphics\Icons\modern-install.ico"
!define MUI_UNICON "${NSISDIR}\Contrib\Graphics\Icons\modern-uninstall.ico"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "SimpChinese"
!insertmacro MUI_LANGUAGE "English"

; ---------------------------------------------------------------------------
; 文件区：打包构建目录中的可执行文件 + Qt 运行库（由 windeployqt 预先收集）
; ---------------------------------------------------------------------------
Section "CoreFiles" SEC_CORE
  SectionIn RO
  SetOutPath "$INSTDIR"
  File /r "payload\*.*"
  ; 开始菜单快捷方式
  CreateDirectory "$SMPROGRAMS\LanScreen"
  CreateShortCut "$SMPROGRAMS\LanScreen\LanScreen.lnk" "$INSTDIR\${EXENAME}"
  ; 许可与卸载信息登记
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" \
                  "DisplayName" "${APPNAME}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" \
                  "UninstallString" "$INSTDIR\uninstall.exe"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" \
                  "DisplayVersion" "${APPVERSION}"
  WriteRegStr HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" \
                  "Publisher" "${COMPANYNAME}"
  WriteUninstaller "$INSTDIR\uninstall.exe"
SectionEnd

Section "DesktopShortcut" SEC_DESKTOP
  CreateShortCut "$DESKTOP\LanScreen.lnk" "$INSTDIR\${EXENAME}"
SectionEnd

LangString DESC_CORE ${LANG_SIMPCHINESE} "LanScreen 核心程序与运行库"
LangString DESC_CORE ${LANG_ENGLISH} "LanScreen core program and runtime libraries"
LangString DESC_DESKTOP ${LANG_SIMPCHINESE} "创建桌面快捷方式"
LangString DESC_DESKTOP ${LANG_ENGLISH} "Create desktop shortcut"
!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SEC_CORE} "$(DESC_CORE)"
  !insertmacro MUI_DESCRIPTION_TEXT ${SEC_DESKTOP} "$(DESC_DESKTOP)"
!insertmacro MUI_FUNCTION_DESCRIPTION_END

; ---------------------------------------------------------------------------
; 卸载区
; ---------------------------------------------------------------------------
Section "Uninstall"
  Delete "$INSTDIR\uninstall.exe"
  RMDir /r "$INSTDIR"
  RMDir /r "$SMPROGRAMS\LanScreen"
  Delete "$DESKTOP\LanScreen.lnk"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}"
SectionEnd
