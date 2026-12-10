package com.lanscreen.tv.diagnostics

import android.content.Context
import android.os.Build
import android.os.Process
import android.util.Log
import com.lanscreen.tv.BuildConfig
import java.io.BufferedReader
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.io.InputStreamReader
import java.io.OutputStreamWriter
import java.io.RandomAccessFile
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * TV 端调试日志总线（黑屏排查专用）：
 *
 * 1. 事件直写（event）：关键状态点（会话状态机/解码器/首包首帧/UI overlay/更新流程）
 *    直接落盘到 filesDir/logs/app-<时间戳>.log —— 不依赖 logcat 权限，TCL ROM 上
 *    logcat 可能被限制时这条通道仍然可靠。
 * 2. logcat 采集（LogcatCollector）：后台线程跑 `logcat --pid=<本进程>` 全量采集本进程
 *    日志并入同一个文件（best-effort：部分 ROM exec 失败时仅事件通道可用）。
 *    采集时过滤掉 tag=AppLog 的行，避免 event() 双写重复。
 * 3. 定时上传（Uploader）：每 15s 把所有日志文件的未上传增量 POST 到 PC 接收服务器
 *    （http://<host>:47890/upload，每段一个独立文件，见 scripts/log-receiver.js）。
 *    上传失败不提交 offset、下一轮重试；崩溃后遗留文件由下次启动的进程补传。
 *
 * 全部静默失败：日志系统自身绝不能影响业务（所有 IO 包 try/catch）。
 */
object AppLog {

    private const val TAG = "AppLog"
    /** 单文件上限（超过滚动到 -2/-3…） */
    private const val MAX_FILE_BYTES = 8L * 1024 * 1024
    /** 目录里最多保留几个日志文件（超出删最旧） */
    private const val MAX_FILES = 6
    /** 上传周期 */
    private const val UPLOAD_INTERVAL_MS = 15_000L
    /** 单次 POST 分段大小 */
    private const val UPLOAD_CHUNK_BYTES = 512 * 1024
    /** 每轮上传总预算（首次启动可能要补传上次进程遗留，分轮慢慢传） */
    private const val UPLOAD_MAX_PER_TICK = 4L * 1024 * 1024

    /**
     * 调试期默认上报端点（开发机）。会话开始后由 PlaybackActivity/MainActivity
     * 经 setUploadHost(当前 PC) 覆盖；改正式发布前应移除该默认值。
     */
    const val DEFAULT_UPLOAD_HOST = "192.168.100.104:47890"

    @Volatile private var uploadHost: String = DEFAULT_UPLOAD_HOST
    @Volatile private var initialized = false

    private val lock = Any()
    private var logDir: File? = null
    private var writer: OutputStreamWriter? = null
    private var currentFile: File? = null
    private var part = 1
    private var sessionStamp = ""
    private var deviceSlug = ""
    private var tsFmt = SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.US)

    private var uploadSeq = 0
    /** 文件名 → 已上传字节数（崩溃后重开进程则清零补传遗留文件） */
    private val uploadOffsets = HashMap<String, Long>()

    /** LanApp.onCreate 最早期调用（先于任何业务初始化） */
    fun init(context: Context) {
        synchronized(lock) {
            if (initialized) return
            try {
                deviceSlug = (Build.MODEL ?: "tv").replace(Regex("[^A-Za-z0-9._-]"), "_")
                sessionStamp = SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(Date())
                val dir = File(context.applicationContext.filesDir, "logs")
                dir.mkdirs()
                logDir = dir
                pruneOldLocked(dir)
                openNextFileLocked(dir)
                initialized = true
                writeHeaderLocked()
            } catch (t: Throwable) {
                Log.w(TAG, "AppLog init 失败: ${t.message}")
            }
        }
        startLogcatCollector()
        startUploader()
    }

    /** 关键状态事件：写文件 + Log.i（logcat 采集通道会过滤本 tag 防重复） */
    fun event(category: String, message: String) {
        Log.i(TAG, "[$category] $message")
        // SimpleDateFormat 非线程安全：格式化必须在 lock 内（调用方来自任意线程）
        synchronized(lock) {
            writeLineLocked("[${tsFmt.format(Date())}] [$category] $message")
        }
    }

    /** 会话开始时切换上报端点（连接哪台 PC 就传给哪台） */
    fun setUploadHost(host: String) {
        if (host.isNotBlank()) uploadHost = host
    }

    // ================= 文件写入 =================

    private fun writeHeaderLocked() {
        writeLineLocked("=== LanScreen TV 日志会话 $sessionStamp ===")
        writeLineLocked("app=${BuildConfig.VERSION_NAME}(${BuildConfig.VERSION_CODE}) " +
            "model=${Build.MODEL} manufacturer=${Build.MANUFACTURER} " +
            "android=${Build.VERSION.RELEASE} sdk=${Build.VERSION.SDK_INT} pid=${Process.myPid()}")
        writeLineLocked("upload→$uploadHost（会话开始后切换为当前 PC）")
        writeLineLocked("===")
    }

    private fun writeLineLocked(line: String) {
        val w = writer ?: return
        try {
            val f = currentFile
            if (f != null && f.length() > MAX_FILE_BYTES) rollLocked()
            val w2 = writer ?: return
            w2.write(line)
            w2.write("\n")
            w2.flush()
        } catch (_: Throwable) {}
    }

    private fun rollLocked() {
        val dir = logDir ?: return
        try { writer?.flush(); writer?.close() } catch (_: Throwable) {}
        writer = null
        openNextFileLocked(dir)
        writeLineLocked("--- 滚动到 part $part（超过 $MAX_FILE_BYTES 字节）---")
    }

    private fun openNextFileLocked(dir: File) {
        part += 1
        val name = "app-$sessionStamp" + (if (part > 2) "-${part - 1}" else "") + ".log"
        val f = File(dir, name)
        currentFile = f
        writer = try {
            OutputStreamWriter(FileOutputStream(f, true), Charsets.UTF_8)
        } catch (_: Throwable) {
            currentFile = null
            null
        }
    }

    /** 超出保留数删最旧（part1 是当前会话第一份，按最后修改时间排序即可） */
    private fun pruneOldLocked(dir: File) {
        try {
            val files = dir.listFiles { f -> f.isFile && f.name.startsWith("app-") && f.name.endsWith(".log") }
                ?.sortedBy { it.lastModified() }?.toMutableList() ?: return
            while (files.size >= MAX_FILES) {
                files.removeAt(0).delete()
            }
        } catch (_: Throwable) {}
    }

    // ================= logcat 采集（best-effort） =================

    private fun startLogcatCollector() {
        Thread({
            val pid = Process.myPid()
            while (true) {
                var proc: java.lang.Process? = null
                try {
                    proc = Runtime.getRuntime().exec(arrayOf("logcat", "--pid=$pid", "-v", "threadtime"))
                    val reader = BufferedReader(InputStreamReader(proc.inputStream), 8192)
                    while (true) {
                        val line = reader.readLine() ?: break
                        // 过滤自己 event() 写出的行（tag=AppLog），避免与直写通道重复
                        if (line.contains("AppLog")) continue
                        synchronized(lock) { writeLineLocked(line) }
                    }
                } catch (t: Throwable) {
                    event("diag", "logcat 采集中断: ${t.javaClass.simpleName}: ${t.message}，30s 后重试")
                } finally {
                    try { proc?.destroy() } catch (_: Throwable) {}
                }
                try { Thread.sleep(30_000) } catch (_: InterruptedException) { return@Thread }
            }
        }, "lsc-logcat").apply { isDaemon = true }.start()
    }

    // ================= 定时上传 =================

    private fun startUploader() {
        Thread({
            while (true) {
                try { uploadTick() } catch (_: Throwable) {}
                try { Thread.sleep(UPLOAD_INTERVAL_MS) } catch (_: InterruptedException) { return@Thread }
            }
        }, "lsc-log-up").apply { isDaemon = true }.start()
    }

    private fun uploadTick() {
        if (!initialized) return
        val dir = logDir ?: return
        val host = uploadHost
        if (host.isBlank()) return
        var budget = UPLOAD_MAX_PER_TICK
        // 按文件名排序：旧会话（含崩溃遗留）在前，当前会话在后
        val files = dir.listFiles { f -> f.isFile && f.name.startsWith("app-") && f.name.endsWith(".log") }
            ?.sortedBy { it.name } ?: return
        for (f in files) {
            while (budget > 0) {
                val uploaded = synchronized(uploadOffsets) { uploadOffsets[f.name] ?: 0L }
                val total = try { f.length() } catch (_: Throwable) { break }
                if (uploaded >= total) break
                val wantEnd = minOf(total, uploaded + UPLOAD_CHUNK_BYTES)
                val chunk = readRange(f, uploaded, wantEnd) ?: break
                if (chunk.isEmpty()) break
                postChunk(host, f.name, chunk)
                synchronized(uploadOffsets) { uploadOffsets[f.name] = uploaded + chunk.size }
                budget -= chunk.size
                if (chunk.size < UPLOAD_CHUNK_BYTES) break
            }
            if (budget <= 0) return
        }
    }

    private fun readRange(f: File, start: Long, end: Long): ByteArray? = try {
        RandomAccessFile(f, "r").use { raf ->
            raf.seek(start)
            val len = (end - start).toInt()
            val buf = ByteArray(len)
            var off = 0
            while (off < len) {
                val n = raf.read(buf, off, len - off)
                if (n <= 0) break
                off += n
            }
            if (off == len) buf else if (off > 0) buf.copyOf(off) else null
        }
    } catch (_: Throwable) {
        null
    }

    private fun postChunk(host: String, fileName: String, chunk: ByteArray) {
        val url = URL("http://$host/upload?device=${enc(deviceSlug)}" +
            "&session=${enc(sessionStamp)}&file=${enc(fileName.removeSuffix(".log"))}" +
            "&seq=${uploadSeq++}")
        val conn = url.openConnection() as HttpURLConnection
        try {
            conn.requestMethod = "POST"
            conn.connectTimeout = 5000
            conn.readTimeout = 5000
            conn.doOutput = true
            conn.setFixedLengthStreamingMode(chunk.size)
            conn.setRequestProperty("Content-Type", "application/octet-stream")
            conn.outputStream.use { it.write(chunk) }
            val code = conn.responseCode
            if (code != 200) throw IOException("upload HTTP $code")
        } finally {
            conn.disconnect()
        }
    }

    private fun enc(s: String): String = URLEncoder.encode(s, "UTF-8")
}
