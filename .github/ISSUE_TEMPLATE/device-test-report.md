---
name: 真机测试问题
about: 在真实设备上测试 LanScreen 时遇到的问题（请尽量填全，便于定位）
title: "[TV/PC] 简短描述问题"
labels: bug
assignees: ''
---

## 环境

**Windows 端**
- 系统版本（如 Windows 11 23H2）：
- 是否在远程桌面（RDP）会话中运行：是 / 否
- 显卡型号：
- LanScreen 版本 / 安装包文件名：

**Android 端**
- 设备型号（如 TCL 75QI0G）：
- Android 版本：
- 连接方式：局域网 / adb / 当贝安装
- APK 文件名：

**网络**
- PC 与 TV 是否同网段：
- PC IP / TV IP：

## 问题现象

- 发生在哪一步：安装 / 启动 / 扫描发现 / 配对 / 首帧 / 播放中 / 断开
- 具体表现（黑屏、卡顿、崩溃、无弹窗、花屏……）：
- 是否可稳定复现：必现 / 偶现（约几次一次）

## 期望行为


## 证据（重要）

**Windows 日志**（必附）
路径：`%APPDATA%\LanScreen\logs\lanscreen.log`
请附上与问题时间对应的最后 50 行。

**电视 logcat**（建议附）
```bash
adb -s <TV_IP>:5555 logcat -d | findstr /i "lanscreen ControlClient SessionController MediaCodec AndroidRuntime"
```

**截图 / 录屏**

## 附加信息

- 服务端状态栏显示的采集后端：DXGI / GDI / 未知
- 是否已配对过（设备列表是否显示"已配对"）：
