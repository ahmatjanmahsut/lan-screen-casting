; LanScreen Windows 客户端 NSIS 安装脚本
; 输入：windows-client\build\Release\lanscreen.exe（构建产物）+ Qt 运行库（windeployqt 产物）
; 输出：installer\LanScreen-Setup-1.3.0.exe

!define APPNAME "LanScreen Windows Client"
!define COMPANYNAME "LanScreen"
!define APPVERSION "1.5.5"
!define APPGUID "{{8F2A9E4D-6C31-4B7A-9D58-1A2B3C4D5E6F}}"
!define EXENAME "lanscreen.exe"

; 驱动 payload 开关：makensis /DDRIVER_PAYLOAD=0 lanscreen.nsi
;   0 = 不打包虚拟显示器驱动（本机调试用）；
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
!include "LogicLib.nsh"
!include "x64.nsh"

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
  ; 升级/重装：先停止并移除旧版虚拟屏幕辅助服务，避免覆盖正在运行的 lsc_vdd_helper.exe。
  nsExec::ExecToLog 'sc stop LanScreenVddHelper'
  Sleep 600
  nsExec::ExecToLog 'sc delete LanScreenVddHelper'
  Sleep 200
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

  ; Windows Defender 防火墙入站规则（ports.md §4）：TCP 47821-47830（控制面回退/DLNA HTTP）、
  ; UDP 47820-47827（发现/视频/音频/反馈/副屏接收 47825）、UDP 5353（mDNS 组播）。先删后加保证幂等。
  DetailPrint "配置 Windows 防火墙入站规则..."
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen TCP 47821-47830"'
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="LanScreen TCP 47821-47830" dir=in action=allow protocol=TCP localport=47821-47830 program="$INSTDIR\${EXENAME}" profile=any enable=yes'
  Pop $0
  ${If} $0 != 0
    DetailPrint "警告：添加 TCP 防火墙规则失败（退出码 $0）"
  ${EndIf}
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen UDP 47820-47827"'
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="LanScreen UDP 47820-47827" dir=in action=allow protocol=UDP localport=47820-47827 program="$INSTDIR\${EXENAME}" profile=any enable=yes'
  Pop $0
  ${If} $0 != 0
    DetailPrint "警告：添加 UDP 防火墙规则失败（退出码 $0）"
  ${EndIf}
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen mDNS UDP 5353"'
  nsExec::ExecToLog 'netsh advfirewall firewall add rule name="LanScreen mDNS UDP 5353" dir=in action=allow protocol=UDP localport=5353 program="$INSTDIR\${EXENAME}" profile=any enable=yes'
  Pop $0
  ${If} $0 != 0
    DetailPrint "警告：添加 mDNS 防火墙规则失败（退出码 $0）"
  ${EndIf}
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
; 设备节点创建用随包的 nefcon（MIT）：pnputil /add-driver /install 只能把驱动装到
; 已存在的匹配设备上，不能创建 Root 枚举设备（微软官方给 devcon install 的替代是
; devgen + pnputil，而 devgen 在 WDK 里且明确禁止再分发）。nefcon 是上游 VDD 社区
; 静默安装脚本同款，因此安装包不再需要 WDK/devcon，用户机和 CI 都自包含。
; 目标系统为 Win10 1809+（当前客户端最低支持版本）；安装程序已请求管理员权限。
; ---------------------------------------------------------------------------
!if ${DRIVER_PAYLOAD}
; 驱动安装任一步失败都中止安装。理由：自包含安装包的卖点是"装完就有虚拟屏"，
; 静默降级会留下一个没有扩展能力的客户端，比明确失败更难排查。
; CoreFiles 段已经写好 uninstall.exe，用户仍可从“设置 → 应用”里卸载。
Function VddInstallFailed
  DetailPrint "错误：$R1 失败（退出码 $0）"
  MessageBox MB_ICONSTOP|MB_OK "虚拟显示器驱动安装失败：$R1（退出码 $0）。$\r$\n$\r$\n安装已中止；已复制的程序文件可在“设置 → 应用”中卸载。"
  SetErrorLevel 1
  Abort
FunctionEnd

Section "VirtualDisplay" SEC_VDD
  SetOutPath "$INSTDIR\driver"
  ; 1.2.x 及更早的包装过 devcon.exe；升级后清掉，避免留下已不使用的 WDK 工具。
  Delete "$INSTDIR\driver\devcon.exe"
  File /r "payload\driver\*.*"

  DetailPrint "导入虚拟显示器驱动证书..."
  nsExec::ExecToLog 'certutil -addstore -f Root "$INSTDIR\driver\cert-CN_GlobalSign_Code_Signing_Root_R45__O_GlobalSign_nv_sa__C_BE.cer"'
  Pop $0
  ${If} $0 != 0
    StrCpy $R1 "导入 GlobalSign 根证书"
    Call VddInstallFailed
  ${EndIf}

  nsExec::ExecToLog 'certutil -addstore -f CA "$INSTDIR\driver\cert-CN_GlobalSign_GCC_R45_CodeSigning_CA_2020__O_GlobalSign_nv_sa__C_BE.cer"'
  Pop $0
  ${If} $0 != 0
    StrCpy $R1 "导入 GlobalSign 中间证书"
    Call VddInstallFailed
  ${EndIf}

  nsExec::ExecToLog 'certutil -addstore -f TrustedPublisher "$INSTDIR\driver\cert-CN_SignPath_Foundation__O_SignPath_Foundation__L_Lewes__S_Delaware__C_US.cer"'
  Pop $0
  ${If} $0 != 0
    StrCpy $R1 "导入 SignPath 发布者证书"
    Call VddInstallFailed
  ${EndIf}

  DetailPrint "注册虚拟显示器驱动包..."
  ; 本安装器是 32 位进程：pnputil.exe 只有 64 位版本（SysWOW64 里没有），
  ; 不关 WOW64 文件系统重定向的话 CreateProcess 解析到 SysWOW64\pnputil.exe
  ; 直接失败，nsExec 推入 "error"。certutil 在 SysWOW64 有副本所以不受影响。
  ${DisableX64FSRedirection}
  nsExec::ExecToLog 'pnputil /add-driver "$INSTDIR\driver\MttVDD.inf" /install'
  Pop $0
  ${EnableX64FSRedirection}
  ; 259 (ERROR_NO_MORE_ITEMS) 是**良性**状态：驱动包已在 store 里且设备上的驱动已是最新，
  ; "已添加驱动程序包数: 0" → 没有需要新装的设备。真机复现（1.3.4 重装）：覆盖安装时
  ; pnputil 必返 259，旧逻辑只放行 0/3010 → 报"退出码 259"中止，而驱动其实完全正常
  ; （ROOT\DISPLAY\0000 Status=OK）。259/3010 一律放行，后续 nefcon 步骤会校验真实绑定。
  ${If} $0 != 0
  ${AndIf} $0 != 3010
  ${AndIf} $0 != 259
    StrCpy $R1 "注册虚拟显示器驱动包"
    Call VddInstallFailed
  ${EndIf}
  ${If} $0 == 259
    DetailPrint "驱动包已存在且为最新（pnputil 259），跳过重复注册"
  ${EndIf}

  ; 幂等创建 Root\MttVDD：--no-duplicates 在设备已存在时直接返回成功，比只信
  ; 注册表标记可靠（用户可能在设备管理器里删过设备）。pnputil 不能建节点，
  ; 所以这里必须用 nefcon（随包，无 WDK）。
  DetailPrint "创建虚拟显示设备..."
  nsExec::ExecToLog '"$INSTDIR\driver\nefconc.exe" --create-device-node --hardware-id "Root\MttVDD" --class-name Display --class-guid 4D36E968-E325-11CE-BFC1-08002BE10318 --no-duplicates'
  Pop $0
  ; 259 同为"无事可做"（设备已存在）；nefcon 实测成功返 0，但幂等重装时个别版本会返 259。
  ${If} $0 != 0
  ${AndIf} $0 != 3010
  ${AndIf} $0 != 259
    StrCpy $R1 "创建虚拟显示设备"
    Call VddInstallFailed
  ${EndIf}
  WriteRegStr HKLM "SOFTWARE\LanScreen" "VddDeviceCreated" "1"

  ; 把设备绑定到刚注册的驱动包（DiInstallDriverW）。设备已存在时用于升级驱动。
  DetailPrint "安装虚拟显示器驱动..."
  nsExec::ExecToLog '"$INSTDIR\driver\nefconc.exe" --install-driver --inf-path "$INSTDIR\driver\MttVDD.inf"'
  Pop $0
  ${If} $0 != 0
  ${AndIf} $0 != 3010
  ${AndIf} $0 != 259
    StrCpy $R1 "把驱动绑定到虚拟显示设备"
    Call VddInstallFailed
  ${EndIf}
  ${If} $0 == 3010
    DetailPrint "驱动已安装，需要重启后虚拟显示器才会出现"
  ${EndIf}

  ; 最终存在性校验（不只信退出码）：设备节点必须真的在注册表里。
  ; 上面三步都放行了 259（"无事可做"），若驱动实际没绑上这里才是真正的失败点。
  ReadRegStr $1 HKLM "SYSTEM\CurrentControlSet\Enum\ROOT\DISPLAY\0000" "DeviceDesc"
  ${If} $1 == ""
    StrCpy $R1 "虚拟显示设备节点不存在（驱动未绑定）"
    Call VddInstallFailed
  ${EndIf}
  DetailPrint "虚拟显示设备已就绪：$1"

  ; 驱动从 <VDDPATH>\option.txt 读取可用分辨率；给 TV 常用档位
  CreateDirectory "C:\VirtualDisplayDriver"
  CopyFiles /SILENT "$INSTDIR\driver\option.txt" "C:\VirtualDisplayDriver\option.txt"
  WriteRegStr HKLM "SOFTWARE\MikeTheTech\VirtualDisplayDriver" "VDDPATH" "C:\VirtualDisplayDriver"

  ; 虚拟屏幕默认关闭：VDD 26.12.3 不支持 <count>0</count>（会被强制改回 1），
  ; 真正的开关是禁用/启用 Root\MttVDD 设备节点。普通用户无权操作 PnP 设备，
  ; 因此注册随包的 lsc_vdd_helper.exe 为 LocalSystem 服务（命名管道按需开关），
  ; 安装结束时先禁用设备，只有应用里选择“扩展”或打开开关时才启用。
  ${If} ${FileExists} "$INSTDIR\lsc_vdd_helper.exe"
    DetailPrint "注册虚拟屏幕辅助服务..."
    nsExec::ExecToLog 'sc create LanScreenVddHelper binpath= "\"$INSTDIR\lsc_vdd_helper.exe\" --service" start= auto DisplayName= "LanScreen Virtual Display Helper"'
    Pop $0
    ${If} $0 != 0
      ; 已存在（升级/重复安装）时改为更新配置
      nsExec::ExecToLog 'sc config LanScreenVddHelper binpath= "\"$INSTDIR\lsc_vdd_helper.exe\" --service" start= auto'
      Pop $0
      ${If} $0 != 0
        DetailPrint "警告：注册虚拟屏幕辅助服务失败（退出码 $0）"
      ${EndIf}
    ${EndIf}
    nsExec::ExecToLog 'sc description LanScreenVddHelper "LanScreen virtual display switch helper"'

    DetailPrint "默认关闭虚拟屏幕..."
    nsExec::ExecToLog '"$INSTDIR\lsc_vdd_helper.exe" disable'
    Pop $0
    ${If} $0 != 0
      DetailPrint "警告：默认关闭虚拟屏幕失败（退出码 $0），首次启动 LanScreen 时会再次关闭"
    ${EndIf}

    DetailPrint "启动虚拟屏幕辅助服务..."
    nsExec::ExecToLog 'sc start LanScreenVddHelper'
    Pop $0
    ${If} $0 != 0
    ${AndIf} $0 != 1056
      ; 服务起不来时不能把设备留在禁用态（否则应用无法再开启虚拟屏）：回退为启用。
      DetailPrint "警告：虚拟屏幕辅助服务启动失败（退出码 $0），回退启用虚拟屏幕"
      nsExec::ExecToLog '"$INSTDIR\lsc_vdd_helper.exe" enable'
    ${EndIf}
  ${Else}
    DetailPrint "警告：缺少 lsc_vdd_helper.exe，跳过虚拟屏幕默认关闭配置"
  ${EndIf}
  DetailPrint "虚拟显示器就绪：默认关闭，应用内选择扩展或打开开关时启用"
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
; 先删设备/驱动包，再删文件：nefconc.exe 和 MttVDD.inf 要等驱动清理完才能删。
; 卸载不阻断：任何一步失败只 DetailPrint 警告，避免驱动残留把卸载卡死。
; ---------------------------------------------------------------------------
Section "Uninstall"
  ; 先停止并删除虚拟屏幕辅助服务（释放 lsc_vdd_helper.exe 并避免遗留服务）
  DetailPrint "移除虚拟屏幕辅助服务..."
  nsExec::ExecToLog 'sc stop LanScreenVddHelper'
  Sleep 400
  nsExec::ExecToLog 'sc delete LanScreenVddHelper'

  ; nefcon 按 HardwareID 枚举设备，不需要设备实例路径（NSIS 里无法可靠枚举）。
  ${If} ${FileExists} "$INSTDIR\driver\nefconc.exe"
    DetailPrint "移除虚拟显示设备..."
    nsExec::ExecToLog '"$INSTDIR\driver\nefconc.exe" --remove-device-node --hardware-id "Root\MttVDD" --class-guid 4D36E968-E325-11CE-BFC1-08002BE10318'
    Pop $0
    ${If} $0 != 0
    ${AndIf} $0 != 3010
      DetailPrint "警告：移除虚拟显示设备失败（退出码 $0），继续卸载"
    ${EndIf}

    ; 清掉驱动仓库里所有同名包（--remove-device-node 只删“没设备再用”的那份）。
    DetailPrint "清理虚拟显示器驱动包..."
    nsExec::ExecToLog '"$INSTDIR\driver\nefconc.exe" --remove-driver-store-package --inf-name "MttVDD.inf" --class-guid 4D36E968-E325-11CE-BFC1-08002BE10318'
    Pop $0
    ${If} $0 != 0
      DetailPrint "警告：清理驱动包失败（退出码 $0），继续卸载"
    ${EndIf}
  ${EndIf}

  ; 兼容兜底：按 pnputil 语法再删一次。/uninstall /force 会先断开设备再删包；
  ; 部分系统只接受驱动仓库发布名（oem#.inf），失败无害。
  ${If} ${FileExists} "$INSTDIR\driver\MttVDD.inf"
    ${DisableX64FSRedirection}
    nsExec::ExecToLog 'pnputil /delete-driver "$INSTDIR\driver\MttVDD.inf" /uninstall /force'
    Pop $0
    ${EnableX64FSRedirection}
    ${If} $0 != 0
      DetailPrint "提示：pnputil 删除驱动包未成功（退出码 $0），驱动可能已由 nefcon 清理"
    ${EndIf}
  ${EndIf}

  DeleteRegValue HKLM "SOFTWARE\LanScreen" "VddDeviceCreated"
  ; 删除安装时创建的防火墙规则
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen TCP 47821-47830"'
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen UDP 47820-47827"'
  nsExec::ExecToLog 'netsh advfirewall firewall delete rule name="LanScreen mDNS UDP 5353"'
  DeleteRegKey HKLM "SOFTWARE\MikeTheTech\VirtualDisplayDriver"
  ; 这是本安装包创建的 VDD 设置目录（与上游默认路径一致），只含 option.txt。
  RMDir /r "C:\VirtualDisplayDriver"

  ; 证书清理（默认不删，按需启用）：
  ; 这 3 张是 GlobalSign/SignPath 的公共信任锚，可能被其他软件共用；从 Root/CA
  ; 删除还可能连系统自带的同款证书一起删掉，企业环境通常希望保留。确需清理时
  ; 取消下面三行注释（按 CN 匹配）：
  ; nsExec::ExecToLog 'certutil -delstore TrustedPublisher "SignPath Foundation"'
  ; nsExec::ExecToLog 'certutil -delstore CA "GlobalSign GCC R45 CodeSigning CA 2020"'
  ; nsExec::ExecToLog 'certutil -delstore Root "GlobalSign Code Signing Root R45"'

  Delete "$INSTDIR\uninstall.exe"
  RMDir /r "$INSTDIR"
  RMDir /r "$SMPROGRAMS\LanScreen"
  Delete "$DESKTOP\LanScreen.lnk"
  DeleteRegKey HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APPGUID}"
SectionEnd
