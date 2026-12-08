package com.lanscreen.tv.input

import android.view.KeyEvent
import com.lanscreen.tv.control.ControlClient
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

/**
 * 输入回传（A12）：遥控器/手柄事件 → INPUT_EVENT → TCP。
 * - 限流 500 events/s（协议 §11）
 * - 鼠标模式：方向键移动光标、OK 单击、长按拖动、BACK 退出
 * - 释放控制：KIND_RELEASE / ACTION_RELEASE
 *
 * 会话建立后由播放页调用 bind(client)；在此之前事件静默丢弃。
 */
class InputDispatcher(client: ControlClient? = null) {

    @Volatile private var client: ControlClient? = client

    private val seq = AtomicInteger(0)
    private val sentCount = AtomicLong(0)
    private val windowStart = AtomicLong(0)
    private val windowCount = AtomicLong(0)
    private val mouseState = MouseModeState()

    @Volatile var controlActive: Boolean = false
        private set

    fun bind(c: ControlClient) {
        client = c
    }

    /** 进入控制模式 */
    fun enterControl() {
        controlActive = true
        mouseState.exit()
    }

    /** 退出控制模式（TV 端一键释放） */
    fun releaseControl() {
        if (controlActive) {
            send(
                kind = KeyMap.KIND_RELEASE, action = KeyMap.ACTION_RELEASE,
                keyCode = 0, scanCode = 0,
            )
            controlActive = false
        }
    }

    fun setMouseMode(enabled: Boolean) {
        if (enabled) mouseState.enter() else mouseState.exit()
    }

    val mouseModeActive: Boolean get() = mouseState.enabled

    private fun send(kind: Int, action: Int, keyCode: Int, scanCode: Int,
                     xNorm: Int = 0xFFFF, yNorm: Int = 0xFFFF, buttons: Int = 0, wheel: Int = 0,
                     modifiers: Int = 0, text: String = "", clientTsUs: Long = 0, inputSeq: Int = 0) {
        val c = client ?: return
        try {
            c.sendInputEvent(kind, action, keyCode, scanCode, xNorm, yNorm, buttons, wheel, modifiers,
                text, clientTsUs, inputSeq)
            sentCount.incrementAndGet()
        } catch (_: Exception) {
            // 会话已断开：丢弃输入事件（释放控制时不应崩溃）
        }
    }

    /** 遥控器按键入口（播放页 onKeyDown/onKeyUp 调用） */
    fun onKey(event: KeyEvent, isDown: Boolean): Boolean {
        if (!controlActive) return false
        if (!rateLimit()) return true   // 超限丢弃

        // 鼠标模式拦截
        if (mouseState.enabled) {
            if (isDown) {
                when (event.keyCode) {
                    KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN,
                    KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT -> {
                        val held = event.repeatCount * 50L
                        val consumed = mouseState.onDirection(
                            dpUp = event.keyCode == KeyEvent.KEYCODE_DPAD_UP,
                            dpDown = event.keyCode == KeyEvent.KEYCODE_DPAD_DOWN,
                            dpLeft = event.keyCode == KeyEvent.KEYCODE_DPAD_LEFT,
                            dpRight = event.keyCode == KeyEvent.KEYCODE_DPAD_RIGHT,
                            heldMs = held,
                        )
                        if (consumed) {
                            send(
                                kind = KeyMap.KIND_MOUSE, action = KeyMap.ACTION_MOVE,
                                keyCode = 0, scanCode = 0,
                                xNorm = mouseState.xNorm, yNorm = mouseState.yNorm,
                                clientTsUs = System.currentTimeMillis() * 1000,
                                inputSeq = seq.incrementAndGet(),
                            )
                            return true
                        }
                    }
                    KeyEvent.KEYCODE_DPAD_CENTER, KeyEvent.KEYCODE_ENTER -> {
                        send(
                            kind = KeyMap.KIND_MOUSE,
                            action = if (isDown) KeyMap.ACTION_DOWN else KeyMap.ACTION_UP,
                            keyCode = 0, scanCode = 0,
                            xNorm = mouseState.xNorm, yNorm = mouseState.yNorm,
                            buttons = 1,
                            clientTsUs = System.currentTimeMillis() * 1000,
                            inputSeq = seq.incrementAndGet(),
                        )
                        return true
                    }
                    KeyEvent.KEYCODE_BACK -> {
                        // BACK 退出鼠标模式（不回传）
                        mouseState.exit()
                        return true
                    }
                }
            }
            return false   // 鼠标模式下其它键不拦截
        }

        // 普通键模式：映射 Windows VK
        val vk = KeyMap.toWindowsVk(event.keyCode) ?: return false
        val action = if (isDown) KeyMap.ACTION_DOWN else KeyMap.ACTION_UP
        send(
            kind = KeyMap.KIND_KEY, action = action,
            keyCode = vk, scanCode = 0,
            modifiers = KeyMap.modifiersOf(event),
            clientTsUs = System.currentTimeMillis() * 1000,
            inputSeq = seq.incrementAndGet(),
        )
        return true
    }

    /** 手柄轴/按键（可选，遥控器以外的输入设备） */
    fun onGenericMotion(x: Float, y: Float) {
        if (!controlActive || !rateLimit()) return
        send(
            kind = KeyMap.KIND_MOUSE, action = KeyMap.ACTION_MOVE,
            keyCode = 0, scanCode = 0,
            xNorm = ((x + 1f) / 2f * 0xFFFF).toInt().coerceIn(0, 0xFFFF),
            yNorm = ((y + 1f) / 2f * 0xFFFF).toInt().coerceIn(0, 0xFFFF),
            clientTsUs = System.currentTimeMillis() * 1000,
            inputSeq = seq.incrementAndGet(),
        )
    }

    /** 500 events/s 限流 */
    private fun rateLimit(): Boolean {
        val now = System.currentTimeMillis()
        val window = windowStart.get()
        if (now - window >= 1000) {
            windowStart.set(now)
            windowCount.set(0)
        }
        return windowCount.incrementAndGet() <= 500
    }

    fun sentTotal(): Long = sentCount.get()
}
