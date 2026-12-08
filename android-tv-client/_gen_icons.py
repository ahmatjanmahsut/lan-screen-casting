# -*- coding: utf-8 -*-
"""生成 LanScreen Android 图标/空态插画（规范 §6.23 / §6.16）。
输出 res/drawable/*.xml，全部使用语义令牌引用，禁止字面色值（G1）。"""
import os

DRAWABLE = r"D:\本机项目\lan-screen-casting\android-tv-client\app\src\main\res\drawable"

ICONS = {
    # Material Symbols Outlined path data（官方 24px 网格）
    "ic_device_tv": ("M21,3L3,3C1.9,3 1,3.9 1,5v12c0,1.1 0.9,2 2,2h5v2h8v-2h5c1.1,0 2,-0.9 2,-2V5C23,3.9 22.1,3 21,3z M21,17L3,17L3,5h21z",
                     "@color/text_primary"),
    "ic_device_phone": ("M17,1L7,1C5.9,1 5,1.9 5,3v18c0,1.1 0.9,2 2,2h10c1.1,0 2,-0.9 2,-2V3C19,1.9 18.1,1 17,1z M17,19L7,19L7,5h10v14z",
                        "@color/text_primary"),
    "ic_device_tablet": ("M19,1L5,1C3.9,1 3,1.9 3,3v18c0,1.1 0.9,2 2,2h14c1.1,0 2,-0.9 2,-2V3C21,1.9 20.1,1 19,1z M19,19L5,19L5,5h14v14z",
                         "@color/text_primary"),
    "ic_device_pc": ("M20,18c1.1,0 2,-0.9 2,-2V6c0,-1.1 -0.9,-2 -2,-2H4C2.9,4 2,4.9 2,6v10c0,1.1 0.9,2 2,2H0v2h24v-2h-4zM4,6h16v10H4V6z",
                     "@color/text_primary"),
    "ic_nav_devices": ("M2,7h6v2H2V7z M12,5v2h10V5H12z M2,11h6v2H2V11z M12,9v2h10V9H12z M2,15h6v2H2V15z M12,13v2h10v-2H12z M12,17v2h10v-2H12z",
                       "@color/accent_text"),
    "ic_nav_playback": ("M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2z M10,16.5v-9l7,4.5L10,16.5z",
                        "@color/accent_text"),
    "ic_nav_settings": ("M19.14,12.94c0.04,-0.3 0.06,-0.61 0.06,-0.94c0,-0.32 -0.02,-0.64 -0.07,-0.94l2.03,-1.58c0.18,-0.14 0.23,-0.41 0.12,-0.61l-1.92,-3.32c-0.12,-0.22 -0.37,-0.29 -0.59,-0.22l-2.39,0.96c-0.5,-0.38 -1.03,-0.7 -1.62,-0.94L14.4,2.81c-0.04,-0.24 -0.24,-0.41 -0.48,-0.41h-3.84c-0.24,0 -0.43,0.17 -0.47,0.41L9.25,5.35C8.66,5.59 8.12,5.92 7.63,6.29L5.24,5.33c-0.22,-0.08 -0.47,0 -0.59,0.22L2.74,8.87C2.62,9.08 2.66,9.34 2.86,9.48l2.03,1.58C4.84,11.36 4.8,11.69 4.8,12s0.02,0.64 0.07,0.94l-2.03,1.58c-0.18,0.14 -0.23,0.41 -0.12,0.61l1.92,3.32c0.12,0.22 0.37,0.29 0.59,0.22l2.39,-0.96c0.5,0.38 1.03,0.7 1.62,0.94l0.36,2.54c0.05,0.24 0.24,0.41 0.48,0.41h3.84c0.24,0 0.44,-0.17 0.47,-0.41l0.36,-2.54c0.59,-0.24 1.13,-0.56 1.62,-0.94l2.39,0.96c0.22,0.08 0.47,0 0.59,-0.22l1.92,-3.32c0.12,-0.22 0.07,-0.47 -0.12,-0.61L19.14,12.94zM12,15.6c-1.98,0 -3.6,-1.62 -3.6,-3.6s1.62,-3.6 3.6,-3.6s3.6,1.62 3.6,3.6S13.98,15.6 12,15.6z",
                        "@color/accent_text"),
    "ic_quality": ("M3,17v2h6v-2H3zM3,5v2h12V5H3zM13,21v-2h8v-2h-8v-2h-2v6H13zM7,9v2H3v2h4v2h2V9H7zM21,13v-2H11v2H21zM15,9h2V7h4V5h-4V3h-2V9z",
                   "@color/text_secondary"),
    "ic_layout": ("M3,3h8v8H3V3z M13,3h8v8h-8V3z M3,13h8v8H3V13z M13,13h8v8h-8V13z",
                  "@color/text_secondary"),
    "ic_diagnostics": ("M12,4C7,4 2.7,7.6 1,12c1.7,4.4 6,8 11,8s9.3,-3.6 11,-8C21.3,7.6 17,4 12,4z M12,18c-3.8,0 -7.2,-2.6 -8.8,-6C4.8,8.6 8.2,6 12,6s7.2,2.6 8.8,6C19.2,15.4 15.8,18 12,18z M12,8c-2.2,0 -4,1.8 -4,4s1.8,4 4,4 4,-1.8 4,-4S14.2,8 12,8z",
                       "@color/text_secondary"),
    "ic_scan": ("M12,2C6.5,2 2,6.5 2,12s4.5,10 10,10 10,-4.5 10,-10S17.5,2 12,2z M4,12c0,-4.4 3.6,-8 8,-8 1.9,0 3.6,0.6 4.9,1.7L12,12V4c-4.4,0 -8,3.6 -8,8z",
                "@color/accent_text"),
    "ic_refresh": ("M17.65,6.35C16.2,4.9 14.21,4 12,4c-4.42,0 -7.99,3.58 -7.99,8s3.57,8 7.99,8c3.73,0 6.84,-2.55 7.73,-5.96h-2.08c-0.82,2.33 -3.04,3.96 -5.65,3.96 -3.31,0 -6,-2.69 -6,-6s2.69,-6 6,-6c1.66,0 3.14,0.69 4.22,1.78L13,11h7V4L17.65,6.35z",
                   "@color/accent_text"),
    "ic_back": ("M20,11H7.83l5.59,-5.59L12,4l-8,8 8,8 1.41,-1.41L7.83,13H20V11z",
                "@color/text_primary"),
    "ic_check": ("M9,16.17L4.83,12l-1.42,1.41L9,19 21,7l-1.41,-1.41z",
                 "@color/text_primary"),
    "ic_close": ("M19,6.41L17.59,5 12,10.59 6.41,5 5,6.41 10.59,12 5,17.59 6.41,19 12,13.41 17.59,19 19,17.59 13.41,12z",
                 "@color/text_primary"),
    "ic_warn": ("M1,21h22L12,2 1,21z M12,17.5c-0.83,0 -1.5,-0.67 -1.5,-1.5s0.67,-1.5 1.5,-1.5 1.5,0.67 1.5,1.5 -0.67,1.5 -1.5,1.5z M10.5,9.5h3v4h-3v-4z",
                "@color/text_secondary"),
    "ic_error": ("M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2z M13,17h-2v-2h2v2z M13,13h-2V7h2v6z",
                 "@color/text_secondary"),
    "ic_info": ("M11,7h2v2h-2V7z M11,11h2v6h-2V11z M12,2C6.48,2 2,6.48 2,12s4.48,10 10,10 10,-4.48 10,-10S17.52,2 12,2z",
                "@color/text_secondary"),
    "ic_delete": ("M6,19c0,1.1 0.9,2 2,2h8c1.1,0 2,-0.9 2,-2V7H6V19z M8,9h8v10H8V9z M15.5,4l-1,-1h-5l-1,1H5v2h14V4H15.5z",
                  "@color/text_secondary"),
    "ic_copy": ("M16,1H4C2.9,1 2,1.9 2,3v14h2V3h12V1z M19,5H8C6.9,5 6,5.9 6,7v12c0,1.1 0.9,2 2,2h11c1.1,0 2,-0.9 2,-2V7C21,5.9 20.1,5 19,5z",
                "@color/text_secondary"),
    "ic_power": ("M13,3h-2v10h2V3z M17.8,5.3l-1.4,1.4c1.6,1.2 2.6,3.1 2.6,5.3 0,3.9 -3.1,7 -7,7s-7,-3.1 -7,-7c0,-2.2 1,-4.1 2.6,-5.3L6.2,5.3C4.3,6.9 3,9.3 3,12c0,5 4,9 9,9s9,-4 9,-9C21,9.3 19.7,6.9 17.8,5.3z",
                 "@color/text_secondary"),
    "ic_volume": ("M3,9v6h4l5,5V4L7,9H3z M16.5,12c0,-1.77 -1.02,-3.29 -2.5,-4.03v8.05C15.48,15.29 16.5,13.77 16.5,12z M14,3.23v2.06c2.89,0.86 5,3.54 5,6.71s-2.11,5.85 -5,6.71v2.06c4.01,-0.91 7,-4.49 7,-8.77S18.01,4.14 14,3.23z",
                  "@color/text_secondary"),
    "ic_keyboard": ("M20,5H4C2.9,5 2,5.9 2,7v10c0,1.1 0.9,2 2,2h16c1.1,0 2,-0.9 2,-2V7C22,5.9 21.1,5 20,5z M9,7h2v2H9V7z M9,11h2v2H9V11z M5,7h2v2H5V7z M5,11h2v2H5V11z M7,17h10v2H7V17z M15,11h2v2h-2V11z M15,7h2v2h-2V7z",
                    "@color/text_secondary"),
    "ic_mouse": ("M13,1.07V9h7C19.5,5.06 16.59,1.96 13,1.07z M11,1.07C7.41,1.96 4.5,5.06 4,9h7V1.07z M4,15c0,4.42 3.58,8 8,8s8,-3.58 8,-8v-4H4V15z",
                 "@color/text_secondary"),
    "ic_more": ("M6,12c0,1.1 -0.9,2 -2,2s-2,-0.9 -2,-2 0.9,-2 2,-2 2,0.9 2,2z M14,12c0,1.1 -0.9,2 -2,2s-2,-0.9 -2,-2 0.9,-2 2,-2 2,0.9 2,2z M22,12c0,1.1 -0.9,2 -2,2s-2,-0.9 -2,-2 0.9,-2 2,-2 2,0.9 2,2z",
                "@color/text_tertiary"),
    "ic_chevron_right": ("M10,6L8.59,7.41 13.17,12l-4.58,4.59L10,18l6,-6z",
                         "@color/text_tertiary"),
}

def icon_file(name, path, size, tint):
    return f'''<?xml version="1.0" encoding="utf-8"?>
<!-- C23 icon {name}：Material Symbols Outlined（weight=400/fill=0/grade=0/optical=24，规范 §6.23） -->
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="{size}"
    android:height="{size}"
    android:viewportWidth="24"
    android:viewportHeight="24"
    android:tint="{tint}">
    <path
        android:pathData="{path}"
        android:fillColor="@android:color/white" />
</vector>
'''

for name, (path, tint) in ICONS.items():
    size = "20dp" if name in ("ic_scan", "ic_refresh", "ic_warn", "ic_error", "ic_info",
                              "ic_delete", "ic_copy", "ic_power", "ic_more", "ic_chevron_right") else "24dp"
    with open(os.path.join(DRAWABLE, name + ".xml"), "w", encoding="utf-8", newline="\n") as f:
        f.write(icon_file(name, path, size, tint))

# C16 空态插画：显示器轮廓 + 3 段同心弧 + 基线（几何固定，规范 §6.16）
def empty_svg(name, comment):
    return f'''<?xml version="1.0" encoding="utf-8"?>
<!-- C16 空态插画 {name}：自绘 VectorDrawable，画布 200x160（{comment}，规范 §6.16）。
     元素：圆角显示器轮廓 2dp 描边 text_tertiary + 3 段同心弧 accent_text(100/60/30%) + 40dp 基线。 -->
<vector xmlns:android="http://schemas.android.com/apk/res/android"
    android:width="200dp"
    android:height="160dp"
    android:viewportWidth="200"
    android:viewportHeight="160">
    <!-- 显示器轮廓（圆角 16、2dp 描边） -->
    <path
        android:pathData="M52,28 L148,28 A16,16 0 0 1 164,44 L164,92 A16,16 0 0 1 148,108 L52,108 A16,16 0 0 1 36,92 L36,44 A16,16 0 0 1 52,28 Z"
        android:strokeColor="@color/text_tertiary"
        android:strokeWidth="4"
        android:fillColor="@android:color/transparent" />
    <!-- 同心弧：外（100%） -->
    <path
        android:pathData="M100,84 A28,28 0 0 1 72,56"
        android:strokeColor="@color/accent_text"
        android:strokeWidth="4"
        android:strokeLineCap="round"
        android:fillColor="@android:color/transparent" />
    <!-- 同心弧：中（60%） -->
    <path
        android:pathData="M100,72 A16,16 0 0 1 84,56"
        android:strokeColor="@color/accent_text"
        android:strokeAlpha="0.6"
        android:strokeWidth="4"
        android:strokeLineCap="round"
        android:fillColor="@android:color/transparent" />
    <!-- 同心弧：内（30%） -->
    <path
        android:pathData="M100,60 A4,4 0 0 1 96,56"
        android:strokeColor="@color/accent_text"
        android:strokeAlpha="0.3"
        android:strokeWidth="4"
        android:strokeLineCap="round"
        android:fillColor="@android:color/transparent" />
    <!-- 底部 40dp 基线 -->
    <path
        android:pathData="M80,136 L120,136"
        android:strokeColor="@color/text_tertiary"
        android:strokeWidth="4"
        android:strokeLineCap="round"
        android:fillColor="@android:color/transparent" />
</vector>
'''

with open(os.path.join(DRAWABLE, "ic_empty_devices.xml"), "w", encoding="utf-8", newline="\n") as f:
    f.write(empty_svg("ic_empty_devices", "设备列表无设备"))
with open(os.path.join(DRAWABLE, "ic_empty_search.xml"), "w", encoding="utf-8", newline="\n") as f:
    f.write(empty_svg("ic_empty_search", "扫描无结果"))

print("icons done:", len(ICONS) + 2)
