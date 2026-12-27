package com.lanscreen.tv.settings

import android.os.Bundle
import android.view.LayoutInflater
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.recyclerview.widget.DiffUtil
import androidx.recyclerview.widget.LinearLayoutManager
import androidx.recyclerview.widget.ListAdapter
import androidx.recyclerview.widget.RecyclerView
import com.lanscreen.tv.R
import com.lanscreen.tv.media.VideoDecoder
import com.lanscreen.tv.ui.FormResolver
import com.lanscreen.tv.ui.PillView
import com.lanscreen.tv.ui.TvFocus

/**
 * P-A4 画质页（§7.1）：
 * C01→C02→C05×5（预设/编码/分辨率/帧率/码率）→C08 应用。
 * 预设列表 RecyclerView + ListAdapter + DiffUtil（G4）；
 * 每项右侧显示当前值，下方 font_caption 一行说明（§7.1）。
 */
class QualityActivity : AppCompatActivity() {

    private data class PresetRow(
        val presetId: String, val title: String, val subtitle: String, val supported: Boolean
    )

    private val PRESET_DIFF = object : DiffUtil.ItemCallback<PresetRow>() {
        override fun areItemsTheSame(a: PresetRow, b: PresetRow): Boolean = a.presetId == b.presetId
        override fun areContentsTheSame(a: PresetRow, b: PresetRow): Boolean =
            a.title == b.title && a.subtitle == b.subtitle && a.supported == b.supported
    }

    private lateinit var settings: SettingsStore
    private lateinit var presetAdapter: PresetAdapter

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Daylight v3：TV 强制浅色由 LanApp（Application）统一处理（G14 收敛 1 处）
        setContentView(FormResolver.layoutId(this, "page_quality"))
        settings = SettingsStore(this)

        val list = findViewById<RecyclerView>(R.id.preset_list)
        presetAdapter = PresetAdapter()
        list.layoutManager = LinearLayoutManager(this)
        list.adapter = presetAdapter
        presetAdapter.submitList(buildRows())

        findViewById<View>(R.id.btn_apply)?.setOnClickListener {
            Toast.makeText(this, getString(R.string.quality_applied_hint), Toast.LENGTH_SHORT).show()
        }
        // v3 TV 焦点：应用按钮挂焦点动效；初始焦点给首个可用预设
        findViewById<View>(R.id.btn_apply)?.let { com.lanscreen.tv.ui.TvFocus.apply(it) }
        list.post {
            for (i in 0 until list.childCount) {
                val child = list.getChildAt(i) ?: continue
                if (child.isEnabled) {
                    child.requestFocus()
                    break
                }
            }
        }
    }

    private fun supportsH265(): Boolean = try {
        VideoDecoder.probeHardwareDecoder("video/hevc")
    } catch (e: Exception) {
        false
    }

    /** 惰性构建：避免在字段初始化阶段（主线程）枚举 MediaCodecList */
    private fun buildRows(): List<PresetRow> {
        val h265 = supportsH265()
        val uhd60 = com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 60)
        val uhd30 = com.lanscreen.tv.media.DisplayCaps.hardwareSupports(3840, 2160, 30)
        val display = com.lanscreen.tv.media.DisplayCaps.displayMode()
        val display4k = display != null && display.width >= 3840 && display.height >= 2160
        val recommendedId = QualityPresets.defaultPreset(h265,
            uhd60 = display4k && uhd60, uhd30 = display4k && uhd30).id
        return buildList {
            for (p in QualityPresets.ALL) {
                if (p.id == QualityPresets.AUTO.id) {
                    // 自动档：副标题展示当前能力解析出的实际档位
                    val resolved = QualityPresets.defaultPreset(h265,
                        uhd60 = display4k && uhd60, uhd30 = display4k && uhd30)
                    val rc = resolved.config
                    add(PresetRow(p.id, p.title,
                        "当前：${rc.width}×${rc.height} ${rc.fps}fps ${rc.bitrateKbps / 1000}Mbps" +
                            getString(R.string.quality_recommended), true))
                    continue
                }
                if (p.requiresH265 && !h265) {
                    add(PresetRow(p.id, p.title, getString(R.string.quality_needs_h265), false))
                    continue
                }
                // 4K 档按硬解能力闸门：解不动 4K 的机器禁选（避免黑屏/卡死）
                if (p.id == QualityPresets.UHD4K60.id && !uhd60) {
                    add(PresetRow(p.id, p.title, getString(R.string.quality_needs_uhd60), false))
                    continue
                }
                if (p.id == QualityPresets.UHD4K30.id && !uhd30) {
                    add(PresetRow(p.id, p.title, getString(R.string.quality_needs_uhd30), false))
                    continue
                }
                val c = p.config
                val recommended = if (p.id == recommendedId)
                    getString(R.string.quality_recommended) else ""
                val subtitle = "${c.width}×${c.height}  ${c.fps}fps  ${c.bitrateKbps / 1000}Mbps  " +
                    (if (c.codec == com.lanscreen.tv.proto.Codec.H264) "H.264" else "H.265/自动") + recommended
                add(PresetRow(p.id, p.title, subtitle, true))
            }
        }
    }

    /** 预设适配器（G4：RecyclerView + ListAdapter + DiffUtil；按形态选 item 变体） */
    private inner class PresetAdapter :
        ListAdapter<PresetRow, PresetHolder>(PRESET_DIFF) {

        override fun onCreateViewHolder(parent: ViewGroup, viewType: Int): PresetHolder {
            val v = LayoutInflater.from(parent.context)
                .inflate(FormResolver.itemLayoutId(parent.context, "item_device"), parent, false)
            return PresetHolder(v)
        }

        override fun onBindViewHolder(holder: PresetHolder, position: Int) {
            val row = getItem(position)
            val ctx = holder.itemView.context
            holder.name.text = row.title
            holder.info.text = row.subtitle
            if (!row.supported) {
                holder.pill.setState(PillView.State.FAILED, ctx.getString(R.string.quality_needs_h265))
            } else if (settings.qualityPresetId() == row.presetId) {
                holder.pill.setState(PillView.State.CONNECTED, "✓ ${ctx.getString(R.string.quality_current_suffix)}")
            } else {
                holder.pill.setState(PillView.State.OFFLINE, ctx.getString(R.string.pill_offline))
            }
            holder.itemView.isEnabled = row.supported
            holder.itemView.setOnClickListener {
                if (!row.supported) return@setOnClickListener
                settings.setQualityPresetId(row.presetId)
                Toast.makeText(this@QualityActivity,
                    getString(R.string.quality_applied_toast, row.title), Toast.LENGTH_SHORT).show()
                presetAdapter.submitList(buildRows())
            }
            TvFocus.apply(holder.itemView)
        }
    }

    private inner class PresetHolder(v: View) : RecyclerView.ViewHolder(v) {
        val name: TextView = v.findViewById(R.id.device_name)
        val info: TextView = v.findViewById(R.id.device_info)
        val pill: PillView = v.findViewById(R.id.device_pill)
    }
}
