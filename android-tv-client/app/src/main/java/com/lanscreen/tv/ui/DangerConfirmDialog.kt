package com.lanscreen.tv.ui

import android.app.Dialog
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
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
 * C17 危险确认对话框（§6.17，双端同构）：
 * 标题 font_section → 说明 2 行（不可逆后果）→ 按钮行（左 text「取消」/ 右 danger）。
 * 模态 + scrim；默认焦点「取消」；返回键 = 取消；确认后由调用方执行并 Toast。
 * 宽 min(内容宽, 420dp)（TV 560dp tv_dialog_width）；圆角 20dp；内边距 24dp。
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
        // C17 只有两套布局：基础 dialog_danger.xml 与 TV 宽版 dialog_danger_tv.xml（规范 §6.17）。
        // 不能走 FormResolver.layoutId() 的 compact/rail/tv 三变体约定——手机端会去找
        // dialog_danger_compact 并抛「布局变体缺失」崩溃。
        val ctx = requireContext()
        val layoutId = if (FormResolver.resolve(ctx) == Form.TV) {
            R.layout.dialog_danger_tv
        } else {
            R.layout.dialog_danger
        }
        val v = inflater.inflate(layoutId, container, false)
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
        // 宽度：min(内容宽, dialog_width)；TV 桶取 tv_dialog_width（§6.17）
        val maxW = resources.getDimensionPixelSize(R.dimen.dialog_width)
        val dm = requireActivity().windowManager.currentWindowMetrics.bounds
        val w = minOf(maxW, dm.width())
        dialog?.window?.apply {
            setLayout(w, ViewGroup.LayoutParams.WRAP_CONTENT)
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            // scrim 令牌（§1.1）：取 alpha 通道换算遮罩透明度
            val scrimColor = ContextCompat.getColor(requireContext(), R.color.scrim)
            setDimAmount((scrimColor ushr 24) / 255f)
        }
        // 默认焦点 = 取消（§6.17）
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
