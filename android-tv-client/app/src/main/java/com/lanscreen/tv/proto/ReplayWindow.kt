package com.lanscreen.tv.proto

import java.util.BitSet

/**
 * 重放窗口：highestSeq + 位图（协议 §9）。
 * 判定：
 * - seq > highest：接受并推进
 * - 窗口内且未见过：接受（正常乱序）
 * - 窗口外：拒绝
 */
class ReplayWindow(private val windowSize: Int) {

    private var highest: Long = 0
    private var started = false
    private val seen = BitSet(windowSize)

    @Synchronized
    fun accept(seq: Long): Boolean {
        if (!started) {
            started = true
            highest = seq
            seen.set(indexOf(seq))
            return true
        }
        if (seq > highest) {
            val advance = (seq - highest).toInt()
            if (advance >= windowSize) {
                seen.clear()
            } else {
                // 前进 advance：被挤出窗口的是 [highest-windowSize+1 .. highest-windowSize+advance]
                for (i in 0 until advance) {
                    val evicted = highest - windowSize + 1 + i
                    if (evicted >= 0) seen.clear(indexOf(evicted))
                }
            }
            highest = seq
            seen.set(indexOf(seq))
            return true
        }
        val dist = (highest - seq).toInt()
        if (dist >= windowSize) return false   // 窗口外
        val idx = indexOf(seq)
        return if (seen.get(idx)) false else { seen.set(idx); true }
    }

    /** 检查是否已见过（不改变状态）——重传去重用 */
    @Synchronized
    fun hasSeen(seq: Long): Boolean {
        if (!started) return false
        val dist = (highest - seq).toInt()
        if (dist < 0) return false
        if (dist >= windowSize) return false
        return seen.get(indexOf(seq))
    }

    /** 新密钥 epoch 时清空窗口状态 */
    @Synchronized
    fun reset() {
        highest = 0
        started = false
        seen.clear()
    }

    private fun indexOf(seq: Long): Int = (seq % windowSize).toInt()
}
