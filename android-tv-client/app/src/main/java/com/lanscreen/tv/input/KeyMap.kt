package com.lanscreen.tv.input

import android.view.KeyEvent
import android.view.MotionEvent

/**
 * Android KeyCode → Windows VK 码映射（协议 §16 / KeyMap）。
 * 只映射遥控器/手柄常用键；未知键返回 null（不发送）。
 */
object KeyMap {

    // input_kind（协议 0x0040，见 spec/tags.md）
    const val KIND_KEY = 1
    const val KIND_MOUSE = 2
    const val KIND_WHEEL = 3
    const val KIND_TEXT = 4
    const val KIND_GAMEPAD = 5
    const val KIND_RELEASE = 6     // 释放控制模式

    // input_action（协议 0x0041，见 spec/tags.md）
    const val ACTION_DOWN = 0
    const val ACTION_UP = 1
    const val ACTION_MOVE = 2
    const val ACTION_CLICK = 3
    const val ACTION_RELEASE = 4

    // Windows Virtual-Key codes
    private val keyMap: Map<Int, Int> = mapOf(
        KeyEvent.KEYCODE_DPAD_UP to 0x26,       // VK_UP
        KeyEvent.KEYCODE_DPAD_DOWN to 0x28,     // VK_DOWN
        KeyEvent.KEYCODE_DPAD_LEFT to 0x25,     // VK_LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT to 0x27,    // VK_RIGHT
        KeyEvent.KEYCODE_DPAD_CENTER to 0x0D,   // VK_RETURN（OK 键）
        KeyEvent.KEYCODE_ENTER to 0x0D,
        KeyEvent.KEYCODE_BACK to 0x1B,          // VK_ESCAPE
        KeyEvent.KEYCODE_ESCAPE to 0x1B,
        KeyEvent.KEYCODE_MENU to 0x5D,          // VK_APPS（右键菜单）
        KeyEvent.KEYCODE_TAB to 0x09,
        KeyEvent.KEYCODE_SPACE to 0x20,
        KeyEvent.KEYCODE_SHIFT_LEFT to 0x10,    // VK_SHIFT
        KeyEvent.KEYCODE_CTRL_LEFT to 0x11,     // VK_CONTROL
        KeyEvent.KEYCODE_ALT_LEFT to 0x12,      // VK_MENU
        KeyEvent.KEYCODE_DEL to 0x08,           // VK_BACK
        KeyEvent.KEYCODE_HOME to 0x24,          // VK_HOME
        KeyEvent.KEYCODE_MOVE_END to 0x23,      // VK_END
        KeyEvent.KEYCODE_PAGE_UP to 0x21,
        KeyEvent.KEYCODE_PAGE_DOWN to 0x22,
        KeyEvent.KEYCODE_VOLUME_UP to 0xAF,     // VK_VOLUME_UP
        KeyEvent.KEYCODE_VOLUME_DOWN to 0xAE,
        KeyEvent.KEYCODE_VOLUME_MUTE to 0xAD,
        KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE to 0xB3,
        KeyEvent.KEYCODE_MEDIA_STOP to 0xB2,
        KeyEvent.KEYCODE_MEDIA_PREVIOUS to 0xB1,
        KeyEvent.KEYCODE_MEDIA_NEXT to 0xB0,
        KeyEvent.KEYCODE_MEDIA_REWIND to 0xB1,
        KeyEvent.KEYCODE_MEDIA_FAST_FORWARD to 0xB0,
        // 字母/数字（TV 键盘输入）
        KeyEvent.KEYCODE_A to 0x41, KeyEvent.KEYCODE_B to 0x42, KeyEvent.KEYCODE_C to 0x43,
        KeyEvent.KEYCODE_D to 0x44, KeyEvent.KEYCODE_E to 0x45, KeyEvent.KEYCODE_F to 0x46,
        KeyEvent.KEYCODE_G to 0x47, KeyEvent.KEYCODE_H to 0x48, KeyEvent.KEYCODE_I to 0x49,
        KeyEvent.KEYCODE_J to 0x4A, KeyEvent.KEYCODE_K to 0x4B, KeyEvent.KEYCODE_L to 0x4C,
        KeyEvent.KEYCODE_M to 0x4D, KeyEvent.KEYCODE_N to 0x4E, KeyEvent.KEYCODE_O to 0x4F,
        KeyEvent.KEYCODE_P to 0x50, KeyEvent.KEYCODE_Q to 0x51, KeyEvent.KEYCODE_R to 0x52,
        KeyEvent.KEYCODE_S to 0x53, KeyEvent.KEYCODE_T to 0x54, KeyEvent.KEYCODE_U to 0x55,
        KeyEvent.KEYCODE_V to 0x56, KeyEvent.KEYCODE_W to 0x57, KeyEvent.KEYCODE_X to 0x58,
        KeyEvent.KEYCODE_Y to 0x59, KeyEvent.KEYCODE_Z to 0x5A,
        KeyEvent.KEYCODE_0 to 0x30, KeyEvent.KEYCODE_1 to 0x31, KeyEvent.KEYCODE_2 to 0x32,
        KeyEvent.KEYCODE_3 to 0x33, KeyEvent.KEYCODE_4 to 0x34, KeyEvent.KEYCODE_5 to 0x35,
        KeyEvent.KEYCODE_6 to 0x36, KeyEvent.KEYCODE_7 to 0x37, KeyEvent.KEYCODE_8 to 0x38,
        KeyEvent.KEYCODE_9 to 0x39,
    )

    /** Android keycode → Windows VK；null = 不支持 */
    fun toWindowsVk(keyCode: Int): Int? = keyMap[keyCode]

    /** 修饰键合成（协议 0x0048 bit0 shift bit1 ctrl bit2 alt） */
    fun modifiersOf(event: KeyEvent): Int {
        var m = 0
        if (event.metaState and KeyEvent.META_SHIFT_ON != 0) m = m or 1
        if (event.metaState and KeyEvent.META_CTRL_ON != 0) m = m or 2
        if (event.metaState and KeyEvent.META_ALT_ON != 0) m = m or 4
        return m
    }
}

/**
 * 鼠标模式状态（OK 点击 / 方向键移动 / 长按拖动）。
 * 坐标归一化到 0..65535（协议 0x0044/0x0045 u16）。
 */
class MouseModeState {
    companion object {
        private const val MOVE_STEP_NORMAL = 1200        // 单步移动（归一化单位）
        private const val MOVE_STEP_FAST = 4000          // 长按加速
        private const val FAST_AFTER_MS = 600L
    }

    var enabled = false
    var xNorm = 0x8000   // 中心
    var yNorm = 0x8000
    private var moveHeldSince = 0L
    private var moveHeldDir = 0   // 0=无 1=上 2=下 3=左 4=右

    fun enter() { enabled = true; xNorm = 0x8000; yNorm = 0x8000 }
    fun exit() { enabled = false }

    /** 方向键移动（返回 true 表示已消费） */
    fun onDirection(dpUp: Boolean, dpDown: Boolean, dpLeft: Boolean, dpRight: Boolean,
                    heldMs: Long): Boolean {
        if (!enabled) return false
        val step = if (heldMs > FAST_AFTER_MS) MOVE_STEP_FAST else MOVE_STEP_NORMAL
        if (dpUp) yNorm = (yNorm - step).coerceIn(0, 0xFFFF)
        if (dpDown) yNorm = (yNorm + step).coerceIn(0, 0xFFFF)
        if (dpLeft) xNorm = (xNorm - step).coerceIn(0, 0xFFFF)
        if (dpRight) xNorm = (xNorm + step).coerceIn(0, 0xFFFF)
        return dpUp || dpDown || dpLeft || dpRight
    }
}
