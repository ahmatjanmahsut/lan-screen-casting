package com.lanscreen.tv.ui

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

/**
 * 退出确认对话框（Daylight v3 新增）：
 * 返回键不再直接退出整个应用 —— MainActivity / 任务根上的 PlaybackActivity 按返回时
 * 先弹本对话框，确认后才 finish。默认焦点「取消」（TV 遥控误触防护），返回键 = 取消。
 * 文案可参数化（普通退出 / 结束投送并退出）。
 */
class ExitDialog : DialogFragment() {

    interface Listener {
        fun onExitConfirmed()
    }

    private lateinit var btnCancel: Button
    private lateinit var btnExit: Button

    override fun onCreateDialog(savedInstanceState: Bundle?): Dialog {
        val d = Dialog(requireContext())
        d.requestWindowFeature(Window.FEATURE_NO_TITLE)
        return d
    }

    override fun onCreateView(
        inflater: LayoutInflater, container: ViewGroup?, savedInstanceState: Bundle?
    ): View {
        val ctx = requireContext()
        val isTv = FormResolver.resolve(ctx) == Form.TV
        val v = inflater.inflate(
            if (isTv) R.layout.dialog_exit_tv else R.layout.dialog_exit, container, false
        )
        v.findViewById<TextView>(R.id.exit_title).text =
            arguments?.getString(ARG_TITLE).orEmpty()
        v.findViewById<TextView>(R.id.exit_body).text =
            arguments?.getString(ARG_BODY).orEmpty()
        btnCancel = v.findViewById(R.id.exit_cancel)
        btnExit = v.findViewById(R.id.exit_confirm)
        arguments?.getString(ARG_CONFIRM)?.let { btnExit.text = it }

        btnCancel.setOnClickListener { dismiss() }
        btnExit.setOnClickListener {
            (parentFragment as? Listener ?: activity as? Listener)?.onExitConfirmed()
            dismiss()
        }
        return v
    }

    override fun onStart() {
        super.onStart()
        Dialogs.applyWindow(requireDialog(), FormResolver.resolve(requireContext()) == Form.TV)
        // 默认焦点 = 取消
        btnCancel.requestFocus()
        btnCancel.isFocusableInTouchMode = true
        btnCancel.post { btnCancel.requestFocus() }
    }

    companion object {
        private const val ARG_TITLE = "title"
        private const val ARG_BODY = "body"
        private const val ARG_CONFIRM = "confirm"

        fun newInstance(title: String, body: String, confirm: String? = null): ExitDialog {
            return ExitDialog().apply {
                arguments = Bundle().apply {
                    putString(ARG_TITLE, title)
                    putString(ARG_BODY, body)
                    putString(ARG_CONFIRM, confirm)
                }
            }
        }
    }
}