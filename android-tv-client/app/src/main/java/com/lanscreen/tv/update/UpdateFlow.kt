package com.lanscreen.tv.update

import android.content.Context
import android.util.Log
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch

/**
 * 「下载并安装」流程共享实现：SettingsActivity（设置页确认）与 MainActivity（启动检查确认）
 * 都走这里，避免两处复制粘贴漂移。宿主只需提供回调 UI 反馈。
 *
 * 流程：UpdateDownloader 下载（进度回调 + SHA-256 校验）→ verifyIntegrity（marker 契约落地）→
 * UpdateInstaller.verifySigner（签名证书与本机一致）→
 * UpdateInstaller.installSession（未知源未授权时 onNeedUnknownSourcePermission 引导）。
 * 系统安装状态广播由 manifest 的 StatusReceiver → UpdateInstallRouter 路由回宿主 Callback。
 */
object UpdateFlow {

    /** 下载安装期间的 UI 反馈（回调均在主线程） */
    interface Host : UpdateInstaller.Callback {
        /** 下载进度（0-100） */
        fun onDownloadProgress(percent: Int)
        /** 下载失败 */
        fun onDownloadFailed()
        /** 开始下载 */
        fun onDownloadStarted()
    }

    /** 防连点：同一进程内同一时刻只允许一个下载安装流程 */
    @Volatile
    private var running = false

    fun isRunning(): Boolean = running

    /**
     * 下载 [apkUrl] 并发起安装。在宿主 lifecycleScope 上启动，宿主销毁即取消。
     */
    fun start(owner: LifecycleOwner, context: Context, host: Host, apkUrl: String) {
        if (running) return
        running = true
        host.onDownloadStarted()
        val appContext = context.applicationContext
        val downloader = UpdateDownloader(appContext)
        owner.lifecycleScope.launch(Dispatchers.IO) {
            try {
                val apk = downloader.download(apkUrl) { read, total ->
                    if (total > 0 && read % (1024 * 1024) < 64 * 1024) {
                        val pct = (read * 100 / total).toInt()
                        // 切主线程刷新（进度回调在 IO 线程）
                        android.os.Handler(android.os.Looper.getMainLooper()).post {
                            host.onDownloadProgress(pct)
                        }
                    }
                }
                // marker 完整性契约：下载成功但标记/长度不符 → 拒绝安装
                if (!downloader.verifyIntegrity(apk)) {
                    downloader.cleanup()
                    launch(Dispatchers.Main) {
                        Log.e("UpdateFlow", "完整性校验失败，已清理残留")
                        host.onDownloadFailed()
                        running = false
                    }
                    return@launch
                }
                // 签名信任锚：APK 签名证书必须与本机已安装应用一致（独立于镜像）
                if (!UpdateInstaller.verifySigner(appContext, apk)) {
                    downloader.cleanup()
                    launch(Dispatchers.Main) {
                        Log.e("UpdateFlow", "APK 签名与本应用不一致，拒绝安装")
                        host.onDownloadFailed()
                        running = false
                    }
                    return@launch
                }
                val installer = UpdateInstaller(appContext)
                if (!installer.canInstall()) {
                    launch(Dispatchers.Main) {
                        host.onNeedUnknownSourcePermission()
                        running = false
                    }
                    return@launch
                }
                installer.installSession(apk, host)
                // installSession 的 onSessionCommitted/onFailed 已回主线程；running 交给回调管理
            } catch (_: Exception) {
                // 下载/IO 失败（downloader 已清理残留）
                launch(Dispatchers.Main) {
                    host.onDownloadFailed()
                    running = false
                }
            }
        }
    }

    /** 宿主在收到 onSessionCommitted/onFailed（或引导页返回）后调用，解除防连点 */
    fun markDone() { running = false }
}
