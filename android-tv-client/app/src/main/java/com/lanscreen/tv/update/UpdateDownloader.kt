package com.lanscreen.tv.update

import android.content.Context
import android.util.Log
import java.io.File
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL

/**
 * APK 下载器：HttpURLConnection 流式下载到 getExternalCacheDir()/update.apk，带进度回调。
 *
 * 契约（v1 无第三方依赖）：
 * - Content-Length 可得时，写入字节数必须与之一致，否则视为失败；
 * - 任何失败（IO/校验/中断）都清理残留文件，绝不把半截 APK 交给 PackageInstaller；
 * - 下载成功后写 .ok 标记文件（记录字节数），安装端据此确认文件完整。
 */
class UpdateDownloader(private val context: Context) {

    companion object {
        private const val TAG = "UpdateDownloader"
        /** 目标文件名（external cache 下） */
        const val APK_FILE_NAME = "update.apk"
        /** 完整性标记：下载校验通过后写入，内容为期望字节数 */
        const val OK_MARKER_NAME = "update.apk.ok"
        /** 连接/读取超时（毫秒）：APK 可达几十 MB，读超时放宽 */
        private const val CONNECT_TIMEOUT_MS = 15_000
        private const val READ_TIMEOUT_MS = 30_000
    }

    /** 下载进度回调。必须 fun interface：Kotlin 普通接口不做 lambda SAM 转换 */
    fun interface ProgressListener {
        /** 进度回调：在调用方线程上由 downloader 直接回调（downloader 本身不切线程） */
        fun onProgress(bytesRead: Long, totalBytes: Long)
    }

    /** 下载失败原因 */
    sealed class DownloadException(message: String) : IOException(message) {
        class Http(val code: Int) : DownloadException("HTTP $code")
        /** Content-Length 已声明但实际写入字节数不符（截断/损坏） */
        class LengthMismatch(val expected: Long, val actual: Long) :
            DownloadException("length mismatch: expected=$expected actual=$actual")
        /** 服务器未给出 Content-Length，无法做完整性校验 */
        class NoContentLength : DownloadException("missing Content-Length")
        class Network(cause: Throwable) : DownloadException(cause.message ?: "network error")
    }

    /**
     * 下载产物路径（external cache/update.apk）。与 [download] 使用同一目录，
     * 调用方应优先使用 [download] 返回的 File，本方法只作路径披露用。
     */
    fun targetFile(): File {
        val dir = downloadDir()
        return File(dir, APK_FILE_NAME)
    }

    /** 下载目录：统一 external cache（targetFile 与 download 共用，避免路径漂移） */
    private fun downloadDir(): File =
        context.getExternalCacheDir() ?: File(context.cacheDir, "update")

    /**
     * 同步下载 [url] 到 getExternalCacheDir()/update.apk。必须在子线程调用。
     * 成功返回目标文件；失败抛 [DownloadException] 并清理残留。
     *
     * 国内网络回退：直连失败（网络错误 / 非 200 / 长度不符）依次尝试
     * ghproxy 等镜像（UpdateMirrors.downloadCandidates）；每次候选都从零写并清理残留。
     */
    @Throws(IOException::class)
    fun download(url: String, listener: ProgressListener? = null): File {
        val dir = downloadDir()
        if (!dir.exists()) dir.mkdirs()
        val target = File(dir, APK_FILE_NAME)
        val marker = File(dir, OK_MARKER_NAME)
        // 上一轮残留（半截 APK 或旧标记）一律先清
        cleanup(target, marker)

        val candidates = UpdateMirrors.downloadCandidates(url)
        if (candidates.isEmpty()) {
            throw DownloadException.Network(IOException("下载地址为空"))
        }
        var last: IOException? = null
        for ((index, candidate) in candidates.withIndex()) {
            if (index > 0) listener?.onProgress(0, 0)   // 换镜像：进度归零
            try {
                cleanup(target, marker)
                return downloadOnce(candidate, target, marker, listener)
            } catch (e: DownloadException) {
                cleanup(target, marker)
                last = e
                Log.w(TAG, "下载失败（候选 ${index + 1}/${candidates.size}）: ${e.message}")
            } catch (e: IOException) {
                cleanup(target, marker)
                last = DownloadException.Network(e)
                Log.w(TAG, "下载失败（候选 ${index + 1}/${candidates.size}）: ${e.message}")
            }
        }
        cleanup(target, marker)
        throw last ?: DownloadException.Network(IOException("下载失败"))
    }

    /** 单候选下载（直连或某个镜像）：成功写 marker 并返回文件，失败抛异常由外层换候选 */
    @Throws(IOException::class)
    private fun downloadOnce(
        url: String,
        target: File,
        marker: File,
        listener: ProgressListener?,
    ): File {
        var conn: HttpURLConnection? = null
        try {
            conn = URL(url).openConnection() as HttpURLConnection
            conn.requestMethod = "GET"
            conn.connectTimeout = CONNECT_TIMEOUT_MS
            conn.readTimeout = READ_TIMEOUT_MS
            // GitHub releases 302 到 objects.githubusercontent.com，跟随重定向拿真实文件
            conn.instanceFollowRedirects = true
            conn.setRequestProperty("User-Agent", "LanScreen-TV")

            val code = conn.responseCode
            if (code != HttpURLConnection.HTTP_OK) throw DownloadException.Http(code)

            val declared = conn.contentLengthLong
            if (declared <= 0) throw DownloadException.NoContentLength()

            var written = 0L
            conn.inputStream.use { input ->
                java.io.FileOutputStream(target).use { out ->
                    val buf = ByteArray(64 * 1024)
                    while (true) {
                        val n = input.read(buf)
                        if (n < 0) break
                        out.write(buf, 0, n)
                        written += n
                        listener?.onProgress(written, declared)
                    }
                    out.flush()
                    // 关键校验：写入字节数必须与 Content-Length 一致，防止半截包
                    if (written != declared) throw DownloadException.LengthMismatch(declared, written)
                }
            }
            // 完整性标记：安装端读不到它就拒绝安装（防止历史上留下的同名旧 APK 被误装）
            marker.writeText(written.toString())
            Log.i(TAG, "APK 下载完成：$written 字节 → ${target.absolutePath}")
            return target
        } catch (e: DownloadException) {
            throw e
        } catch (e: IOException) {
            throw DownloadException.Network(e)
        } catch (e: Exception) {
            throw DownloadException.Network(e)
        } finally {
            conn?.disconnect()
        }
    }

    /**
     * 校验 [apk] 是否为本 downloader 最近一次成功下载的完整产物：
     * ok 标记存在、内容与实际字节数一致。安装前必须调用（marker 契约落地）。
     */
    fun verifyIntegrity(apk: File): Boolean {
        val marker = File(downloadDir(), OK_MARKER_NAME)
        if (!apk.exists() || !marker.exists()) return false
        val expected = marker.readText().trim().toLongOrNull() ?: return false
        return apk.length() == expected
    }

    /** 删除下载残留（APK + ok 标记）；静默失败不抛 */
    fun cleanup(target: File? = null, marker: File? = null) {
        val dir = context.getExternalCacheDir()
        val t = target ?: dir?.let { File(it, APK_FILE_NAME) }
        val m = marker ?: dir?.let { File(it, OK_MARKER_NAME) }
        try { t?.delete() } catch (_: Exception) {}
        try { m?.delete() } catch (_: Exception) {}
    }

    /** 下载产物是否完整可用（存在 + ok 标记在） */
    fun isDownloadComplete(): Boolean {
        val dir = context.getExternalCacheDir() ?: return false
        return File(dir, APK_FILE_NAME).exists() && File(dir, OK_MARKER_NAME).exists()
    }
}
