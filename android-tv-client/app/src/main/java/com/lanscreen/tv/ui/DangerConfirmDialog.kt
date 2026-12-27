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
 * 危险确认对话框（Daylight v3，双端同构）：
 * 标题 → 说明（不可逆后果）→ 按钮行（左 tonal「取消」/ 右 error 危险按钮）。
 * 模态 + scrim；默认焦点「取消」；返回键 = 取消；确认后由调用方执行并 Toast。
 * 窗口规格统一走 Dialogs.applyWindow（含 API 28/29 宽度兼容与进出场动画）。
 */
class DangerConfirmDialog : DialogFragment() {

    interface Listener {
        fun onDangerConfirmed(tag: String)
    }

    private lateinit var btnCancel: Button
    private lateinit var btnDanger: Button

    override fun onCreateDialog(savedInstanceState: Bundle?): Dialog {
        val d = Dialog(requireContext())
        d.requestWindowFeature(Window.FEATURE_NO_TITLE)
        return d
    }

    override fun onCreateView(
        inflater: LayoutInflater, container: ViewGroup?, savedInstanceState: Bundle?
    ): View {
        val tv = arguments?.getString(ARG_TAG) ?: ""
        // 只有两套布局：基础 dialog_danger.xml 与 TV 宽版 dialog_danger_tv.xml。
        // 不走 FormResolver.layoutId() 的 compact/rail/tv 三变体约定（手机端会缺布局崩溃）。
        val ctx = requireContext()
        val isTv = FormResolver.resolve(ctx) == Form.TV
        val v = inflater.inflate(
            if (isTv) R.layout.dialog_danger_tv else R.layout.dialog_danger, container, false
        )
        v.findViewById<TextView>(R.id.danger_title).text =
            arguments?.getString(ARG_TITLE).orEmpty()
        v.findViewById<TextView>(R.id.danger_body).text =
            arguments?.getString(ARG_BODY).orEmpty()
        btnCancel = v.findViewById(R.id.danger_cancel)
        btnDanger = v.findViewById(R.id.danger_confirm)
        btnDanger.text = arguments?.getString(ARG_CONFIRM).orEmpty()

        btnCancel.setOnClickListener { dismiss() }
        btnDanger.setOnClickListener {
            (parentFragment as? Listener ?: activity as? Listener)?.onDangerConfirmed(tv)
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
        private const val ARG_TAG = "tag"
        private const val ARG_TITLE = "title"
        private const val ARG_BODY = "body"
        private const val ARG_CONFIRM = "confirm"

        fun newInstance(tag: String, title: String, body: String, confirm: String): DangerConfirmDialog {
            return DangerConfirmDialog().apply {
                arguments = Bundle().apply {
                    putString(ARG_TAG, tag)
                    putString(ARG_TITLE, title)
                    putString(ARG_BODY, body)
                    putString(ARG_CONFIRM, confirm)
                }
            }
        }
    }
}