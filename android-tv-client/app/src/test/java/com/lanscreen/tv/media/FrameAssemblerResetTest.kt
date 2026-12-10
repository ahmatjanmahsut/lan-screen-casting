package com.lanscreen.tv.media

import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * FrameAssembler 的"新 epoch"复位回归测试。
 *
 * 真机根因（TV 1.1.4 + Win 1.3.7）：发送端进程/采集组重建后 frameId 从头开始，
 * 而组帧器只做 `frameId < highestFrameId - 64` 的窗口丢弃、从不复位 → 重连后
 * 所有分片被当"旧帧"丢掉：rx 包数与解密正常、fps=0、累计帧不增长（卡"等待视频流"）。
 */
class FrameAssemblerResetTest {

    private class Recorder : FrameAssembler.Callback {
        val completed = ArrayList<Int>()
        val timedOut = ArrayList<Int>()

        override fun onFrameComplete(frameId: Int, data: ByteArray, keyframe: Boolean,
                                     config: Boolean, sendTsUs: Long) {
            completed += frameId
        }

        override fun onFrameTimeout(frameId: Int, fragCount: Int, missingFrags: IntArray) {
            timedOut += frameId
        }

        override fun onDuplicateFragment() {}
    }

    @Test
    fun backwardKeyframeStartsNewEpochAndCompletes() {
        val rec = Recorder()
        val assembler = FrameAssembler(1160, rec)

        // 旧 epoch：帧 5000 正常组完，highestFrameId=5000
        assembler.offer(5000, 0, 1, byteArrayOf(1), keyframe = true, config = false,
            marker = true, sendTsUs = 0)
        assertEquals(listOf(5000), rec.completed)

        // 新 epoch：frameId 从 1 重新开始的关键帧 → 必须重置窗口并成功组帧
        assembler.offer(1, 0, 1, byteArrayOf(2), keyframe = true, config = false,
            marker = true, sendTsUs = 0)
        assertEquals(listOf(5000, 1), rec.completed)
    }

    @Test
    fun backwardConfigStartsNewEpoch() {
        val rec = Recorder()
        val assembler = FrameAssembler(1160, rec)

        assembler.offer(5000, 0, 1, byteArrayOf(1), keyframe = true, config = false,
            marker = true, sendTsUs = 0)
        // CONFIG 用保留 frameId=0：出现在窗口后方也视为新 epoch
        assembler.offer(0, 0, 1, byteArrayOf(9), keyframe = true, config = true,
            marker = true, sendTsUs = 0)
        assertEquals(listOf(5000, 0), rec.completed)
    }

    @Test
    fun backwardPFrameIsStillDropped() {
        val rec = Recorder()
        val assembler = FrameAssembler(1160, rec)

        assembler.offer(5000, 0, 1, byteArrayOf(1), keyframe = true, config = false,
            marker = true, sendTsUs = 0)
        // 过期 P 帧（窗口外、非关键帧）：保持原来的丢弃语义，不能因此复位
        assembler.offer(1, 0, 1, byteArrayOf(2), keyframe = false, config = false,
            marker = true, sendTsUs = 0)
        assertEquals(listOf(5000), rec.completed)
    }

    @Test
    fun resetClearsWindowAndPending() {
        val rec = Recorder()
        val assembler = FrameAssembler(1160, rec)

        // 帧 5000 只来一半，留下 pending
        assembler.offer(5000, 0, 2, byteArrayOf(1), keyframe = true, config = false,
            marker = false, sendTsUs = 0)
        assertEquals(1, assembler.pendingCount())

        assembler.reset()
        assertEquals(0, assembler.pendingCount())

        // 复位后 frameId=1 的普通 P 帧也能进窗口（无需关键帧触发）
        assembler.offer(1, 0, 1, byteArrayOf(3), keyframe = false, config = false,
            marker = true, sendTsUs = 0)
        assertEquals(listOf(1), rec.completed)
    }
}
