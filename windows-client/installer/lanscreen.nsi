; LanScreen Windows 客户端 NSIS 安装脚本
; 输入：windows-client\build\Release\lanscreen.exe（构建产物）+ Qt 运行库（windeployqt 产物）
; 输出：installer\LanScreen-Setup-1.2.0.exe

!define APPNAME "LanScreen Windows Client"
!define COMPANYNAME "LanScreen"
!define APPVERSION "1.2.0"
!define APPGUID "{{8F2A9E4D-6C31-4B7A-9D58-1A2B3C4D5E6F}}"
!define EXENAME "lanscreen.exe"

; 驱动 payload 开关：makensis /DDRIVER_PAYLOAD=0 lanscreen.nsi
;   0 = 不打包虚拟显示器驱动（CI runner 没有 WDK/devcon.exe 时使用），
;       VirtualDisplay section 与描述项整体跳过，安装包只装核心程序；
;   1 = 默认，打包 payload\driver（由 scripts\prepare-driver-payload.ps1 生成）。
!ifndef DRIVER_PAYLOAD
  !define DRIVER_PAYLOAD 1
!endif

Name "${APPNAME} ${APPVERSION}"
OutFile "LanScreen-Setup-${APPVERSION}.exe"
InstallDir "$PROGRAMFILES64\LanScreen"
InstallDirRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}" "InstallLocation"
RequestExecutionLevel admin
SetCompressor /SOLID lzma

!include "MUI2.nsh"
!include "FileFunc.nsh"
!include "TextFunc.nsh"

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

; ---------------------------------------------------------------------------
; 虚拟显示器驱动（IddCx）：TV 要像外接 HDMI 屏一样支持"扩展/复制"，必须有这块真屏。
; 驱动为 VirtualDrivers/Virtual-Display-Driver（MIT），由 SignPath Foundation 签名；
; 它不是微软 attestation 签名，安装前必须先把证书链导入 受信任的根/中间/发布者，
; 否则 PnP 会报 0x800b0109（根不受信）/ 0xe0000242（发布者不受信）。
;
; CI runner 没有 WDK（devcon.exe 取自 WDK Tools），因此用 /DDRIVER_PAYLOAD=0
; 整段跳过，安装包退化为“仅核心程序”。
; ---------------------------------------------------------------------------
!if ${DRIVER_PAYLOAD}
Section "VirtualDisplay" SEC_VDD
  SetOutPath "$INSTDIR\driver"
  File /r "payload\driver\*.*"

  DetailPrint "导入虚拟显示器驱动证书..."
  nsExec::ExecToLog 'certutil -addstore -f Root "$INSTDIR\driver\cert-CN_GlobalSign_Code_Signing_Root_R45__O_GlobalSign_nv_sa__C_BE.cer"'
  nsExec::ExecToLog 'certutil -addstore -f CA "$INSTDIR\driver\cert-CN_GlobalSign_GCC_R45_CodeSigning_CA_2020__O_GlobalSign_nv_sa__C_BE.cer"'
  nsExec::ExecToLog 'certutil -addstore -f TrustedPublisher "$INSTDIR\driver\cert-CN_SignPath_Foundation__O_SignPath_Foundation__L_Lewes__S_Delaware__C_US.cer"'

  DetailPrint "安装虚拟显示器驱动..."
  nsExec::ExecToLog 'pnputil /add-driver "$INSTDIR\driver\MttVDD.inf" /install'
  ; IDD 是根枚举设备：必须有设备实例才会加载驱动并上报显示器。
  ; 幂等：用我们自己的标记值判断是否已创建（枚举 HardwareID 在 NSIS 里读
  ; REG_MULTI_SZ 不可靠，实测会重复创建出第二块虚拟屏）。
  ReadRegStr $R3 HKLM "SOFTWARE\LanScreen" "VddDeviceCreated"
  StrCmp $R3 "1" vdd_present
    DetailPrint "创建虚拟显示设备..."
    nsExec::ExecToLog '"$INSTDIR\driver\devcon.exe" install "$INSTDIR\driver\MttVDD.inf" Root\MttVDD'
    WriteRegStr HKLM "SOFTWARE\LanScreen" "VddDeviceCreated" "1"
    Goto vdd_done
  vdd_present:
    DetailPrint "虚拟显示设备已存在，跳过创建"
  vdd_done:

  ; 驱动从 <VDDPATH>\option.txt 读取可用分辨率；给 TV 常用档位
  CreateDirectory "C:\VirtualDisplayDriver"
  CopyFiles /SILENT "$INSTDIR\driver\option.txt" "C:\VirtualDisplayDriver\option.txt"
  WriteRegStr HKLM "SOFTWARE\MikeTheTech\VirtualDisplayDriver" "VDDPATH" "C:\VirtualDisplayDriver"
  DetailPrint "虚拟显示器就绪：显示设置里应出现 Virtual Display Driver"
SectionEnd

LangString DESC_VDD ${LANG_SIMPCHINESE} "安装虚拟显示器驱动（扩展屏 / 复制屏）"
LangString DESC_VDD ${LANG_ENGLISH} "Install virtual display driver (extend / clone)"
!endif

LangString DESC_CORE ${LANG_SIMPCHINESE} "LanScreen 核心程序与运行库"
LangString DESC_CORE ${LANG_ENGLISH} "LanScreen core program and runtime libraries"
LangString DESC_DESKTOP ${LANG_SIMPCHINESE} "创建桌面快捷方式"
LangString DESC_DESKTOP ${LANG_ENGLISH} "Create desktop shortcut"
!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SEC_CORE} "$(DESC_CORE)"
  !insertmacro MUI_DESCRIPTION_TEXT ${SEC_DESKTOP} "$(DESC_DESKTOP)"
!if ${DRIVER_PAYLOAD}
  !insertmacro MUI_DESCRIPTION_TEXT ${SEC_VDD} "$(DESC_VDD)"
!endif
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
