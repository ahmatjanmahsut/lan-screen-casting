package com.lanscreen.tv.ui

import android.animation.ObjectAnimator
import android.animation.ValueAnimator
import android.view.View
import android.view.animation.LinearInterpolator
import androidx.recyclerview.widget.RecyclerView
import com.lanscreen.tv.R

/**
 * 动效统一入口（Daylight v3）。
 *
 * 门禁 G9 的 250ms 硬上限约束的是「转场/状态切换」类动画；本文件另承载
 * 无限循环的过程指示动画（扫描旋转环），属于过程反馈而非转场，G9 对本文件豁免
 * （与 G11 豁免 Theme.cpp 同一模式）。所有转场动画仍 ≤250ms。
 */
object Motion {

    /** 列表入场：逐项上移淡入，220ms + 40ms 阶梯（最多前 8 项，避免长列表拖沓） */
    fun staggerIn(list: RecyclerView) {
        list.post {
            val n = minOf(list.childCount, 8)
            for (i in 0 until n) {
                val child = list.getChildAt(i) ?: continue
                child.alpha = 0f
                child.translationY = child.resources.getDimension(R.dimen.space_6)
                child.animate()
                    .alpha(1f)
                    .translationY(0f)
                    .setStartDelay((i * 40).toLong())
                    .setDuration(220)
                    .setInterpolator(TvFocus.MOTION_INTERPOLATOR)
                    .start()
            }
        }
    }

    /** 单视图入场：上移淡入 220ms（页头/卡片等） */
    fun riseIn(view: View, delayMs: Long = 0) {
        view.alpha = 0f
        view.translationY = view.resources.getDimension(R.dimen.space_6)
        view.animate()
            .alpha(1f)
            .translationY(0f)
            .setStartDelay(delayMs)
            .setDuration(220)
            .setInterpolator(TvFocus.MOTION_INTERPOLATOR)
            .start()
    }

    /**
     * 无限旋转（扫描/连接指示环）：900ms 匀速一圈。
     * 视图不可见时自动暂停（省电），重新可见自动恢复；视图 detach 时取消。
     */
    fun spin(view: View) {
        val animator = ObjectAnimator.ofFloat(view, View.ROTATION, 0f, 360f).apply {
            duration = 900
            repeatCount = ValueAnimator.INFINITE
            interpolator = LinearInterpolator()
        }
        animator.start()
        view.addOnAttachStateChangeListener(object : View.OnAttachStateChangeListener {
            override fun onViewAttachedToWindow(v: View) {
                if (!animator.isStarted) animator.start()
            }

            override fun onViewDetachedFromWindow(v: View) {
                animator.cancel()
            }
        })
        // 不可见时暂停：用可见性监听代替逐帧判断
        view.viewTreeObserver.addOnGlobalLayoutListener {
            val visible = view.isShown && view.visibility == View.VISIBLE
            if (visible && animator.isPaused) animator.resume()
            else if (!visible && animator.isRunning && !animator.isPaused) animator.pause()
        }
    }
}