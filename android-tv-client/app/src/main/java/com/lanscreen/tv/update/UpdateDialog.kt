package com.lanscreen.tv.update

import android.app.Dialog
import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.widget.Button
import android.widget.TextView
import androidx.fragment.app.DialogFragment
import com.lanscreen.tv.R
import com.lanscreen.tv.ui.Dialogs
import com.lanscreen.tv.ui.FormResolver
import com.lanscreen.tv.ui.Form

/**
 * 在线更新确认对话框（Daylight v3，与 DangerConfirmDialog 同构）：
 * 「发现新版本 X.Y.Z（当前 A.B.C），是否下载并安装？」
 * 按钮「立即更新」（accent 主按钮）/「以后再说」（tonal 取消）。
 * 确认后由宿主 Activity 实现的 Listener 执行下载与 PackageInstaller 安装；
 * 默认焦点「以后再说」，返回键 = 取消（不打断用户）。
 * 窗口规格统一走 Dialogs.applyWindow（含 API 28/29 宽度兼容与进出场动画）。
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
        // 与 DangerConfirmDialog 一致：只有两套布局 dialog_update / dialog_update_tv。
        val ctx = requireContext()
        val isTv = FormResolver.resolve(ctx) == Form.TV
        val v = inflater.inflate(
            if (isTv) R.layout.dialog_update_tv else R.layout.dialog_update, container, false
        )
        val current = BuildVersion.current()
        val remote = arguments?.getString(ARG_VERSION).orEmpty()

        v.findViewById<TextView>(R.id.update_title).text =
            getString(R.string.update_found_title, remote)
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
        Dialogs.applyWindow(requireDialog(), FormResolver.resolve(requireContext()) == Form.TV)
        // 默认焦点 = 「以后再说」（更新不强制，取消优先，符合 TV 遥控误触防护）
        btnCancel.requestFocus()
        btnCancel.isFocusableInTouchMode = true
        btnCancel.post { btnCancel.requestFocus() }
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