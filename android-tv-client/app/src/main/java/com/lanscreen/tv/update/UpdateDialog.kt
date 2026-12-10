package com.lanscreen.tv.update

import android.app.Dialog
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.widget.Button
import android.widget.TextView
import androidx.core.content.ContextCompat
import androidx.fragment.app.DialogFragment
import com.lanscreen.tv.R

/**
 * 在线更新确认对话框（风格与 DangerConfirmDialog 同构：标题 → 说明 → 左取消/右确认）：
 * 「发现新版本 X.Y.Z（当前 A.B.C），是否下载并安装？」
 * 按钮「立即更新」（右侧 accent 主按钮）/「以后再说」（左侧取消）。
 * 确认后由宿主 Activity 实现的 Listener 执行下载与 PackageInstaller 安装；
 * 默认焦点「以后再说」，返回键 = 取消（不打断用户）。
 */
class UpdateDialog : DialogFragment() {

    interface Listener {
        /** 用户点了「立即更新」：宿主负责启动下载 + PackageInstaller（见 UpdateInstaller） */
        fun onUpdateConfirmed(version: String, apkUrl: String)
    }

    private lateinit var btnCancel: Button
    private lateinit var btnUpdate: Button

    override fun onCreateDialog(savedInstanceState: Bundle?): Dialog {
        val d = Dialog(requireContext())
        d.requestWindowFeature(Window.FEATURE_NO_TITLE)
        return d
    }

    override fun onCreateView(
        inflater: LayoutInflater, container: ViewGroup?, savedInstanceState: Bundle?
    ): View {
        // 与 DangerConfirmDialog 一致：只有两套布局 dialog_update / dialog_update_tv，
        // 不走 FormResolver.layoutId() 三变体约定（compact 手机端会缺布局崩溃）。
        val ctx = requireContext()
        val layoutId = if (com.lanscreen.tv.ui.FormResolver.resolve(ctx) == com.lanscreen.tv.ui.Form.TV) {
            R.layout.dialog_update_tv
        } else {
            R.layout.dialog_update
        }
        val v = inflater.inflate(layoutId, container, false)
        val current = BuildVersion.current()
        val remote = arguments?.getString(ARG_VERSION).orEmpty()

        v.findViewById<TextView>(R.id.update_title).text =
            getString(R.string.update_found_title, remote)
        // 说明正文：发现新版本 X.Y.Z（当前 A.B.C），是否下载并安装？
        v.findViewById<TextView>(R.id.update_body).text =
            getString(R.string.update_found_body, remote, current)
        btnCancel = v.findViewById(R.id.update_later)
        btnUpdate = v.findViewById(R.id.update_now)

        btnCancel.setOnClickListener { dismiss() }
        btnUpdate.setOnClickListener {
            val url = arguments?.getString(ARG_URL).orEmpty()
            if (url.isNotEmpty()) {
                (parentFragment as? Listener ?: activity as? Listener)?.onUpdateConfirmed(remote, url)
            }
            dismiss()
        }
        return v
    }

    override fun onStart() {
        super.onStart()
        // 窗口规格：宽度 = min(内容宽, dialog_width)；TV 桶取 tv_dialog_width（560dp，§6.17 同款）。
        // currentWindowMetrics 是 API 30+，minSdk 28 的 Android 9/10 TV 盒子会 NoSuchMethodError，
        // 低版本用 displayMetrics 兜底（DangerConfirmDialog 的同款写法是既有隐患，此处不扩散）。
        val maxW = resources.getDimensionPixelSize(R.dimen.dialog_width)
        val isTv = com.lanscreen.tv.ui.FormResolver.resolve(requireContext()) ==
            com.lanscreen.tv.ui.Form.TV
        val w = if (isTv) {
            val tvMax = resources.getDimensionPixelSize(R.dimen.tv_dialog_width)
            minOf(tvMax, screenWidthCompat())
        } else {
            minOf(maxW, screenWidthCompat())
        }
        dialog?.window?.apply {
            setLayout(w, ViewGroup.LayoutParams.WRAP_CONTENT)
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            val scrimColor = ContextCompat.getColor(requireContext(), R.color.scrim)
            setDimAmount((scrimColor ushr 24) / 255f)
        }
        // 默认焦点 = 「以后再说」（更新不强制，取消优先，符合 TV 遥控误触防护）
        btnCancel.requestFocus()
        btnCancel.isFocusableInTouchMode = true
        btnCancel.post { btnCancel.requestFocus() }
    }

    /** 屏幕可用宽度：API 30+ 用 currentWindowMetrics，低版本回退 displayMetrics（API 28 兼容） */
    private fun screenWidthCompat(): Int {
        return if (Build.VERSION.SDK_INT >= 30) {
            requireActivity().windowManager.currentWindowMetrics.bounds.width()
        } else {
            @Suppress("DEPRECATION")
            requireActivity().windowManager.defaultDisplay.let { d ->
                val size = android.util.DisplayMetrics()
                d.getRealMetrics(size)
                size.widthPixels
            }
        }
    }

    companion object {
        private const val ARG_VERSION = "version"
        private const val ARG_URL = "url"

        fun newInstance(version: String, apkUrl: String): UpdateDialog {
            return UpdateDialog().apply {
                arguments = Bundle().apply {
                    putString(ARG_VERSION, version)
                    putString(ARG_URL, apkUrl)
                }
            }
        }
    }
}
