package com.lanscreen.tv.update

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentSender
import android.content.pm.PackageInstaller
import android.net.Uri
import android.os.Build
import android.provider.Settings
import android.util.Log
import java.io.File
import java.io.OutputStream

/**
 * 当前版本名读取：统一入口，便于未来切到其他来源（v1 直接读 BuildConfig.VERSION_NAME）。
 */
object BuildVersion {
    fun current(): String = com.lanscreen.tv.BuildConfig.VERSION_NAME
}

/**
 * PackageInstaller 安装器（系统自带 API，无第三方依赖）：
 * 把 UpdateDownloader 下载好的 APK 通过 SessionParams(MODE_FULL_INSTALL) 装入会话。
 *
 * 完整安装状态链（commit 结果只通过 statusReceiver 的 IntentSender 返回，必须接住）：
 * - EXTRA_STATUS = STATUS_PENDING_USER_ACTION：用户未开"安装未知应用"（或系统需要确认），
 *   取 EXTRA_INTENT 用 startActivity 引导用户；TV 端即系统安装确认页，用户点"安装"才落地。
 * - EXTRA_STATUS = STATUS_SUCCESS：安装成功。
 * - EXTRA_STATUS = STATUS_FAILURE*：安装失败（含未授权场景，不会抛异常回来）。
 *
 * 权限要求：Manifest 已声明 REQUEST_INSTALL_PACKAGES；发起前用 canRequestPackageInstalls()
 * 判断，未授权时引导 Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES（canRequestPackageInstalls
 * 需 API 26+，本项目 minSdk 28 恒可用）。
 *
 * Android 14（targetSdk 35）强制：mutable PendingIntent 的 Intent 必须显式指定 package，
 * 否则系统抛异常 —— 这里的状态 Intent 一律 setPackage(本包)。
 */
class UpdateInstaller(private val context: Context) {

    companion object {
        private const val TAG = "UpdateInstaller"
        /** 状态广播 action：必须与本包显式（setPackage）发送/接收（Android 14 mutable PI 要求） */
        const val ACTION_INSTALL_STATUS = "com.lanscreen.tv.UPDATE_INSTALL_STATUS"
        /** 宿主跨回调传递的 key：待安装 APK 绝对路径 */
        const val EXTRA_APK_PATH = "apk_path"

        /**
         * 签名信任锚：待装 APK 的签名证书必须与本机已安装应用一致（独立于下载镜像，
         * 镜像即使替换 APK 也过不了这一关）。minSdk 28 → GET_SIGNING_CERTIFICATES /
         * getPackageArchiveInfo 恒可用。APK 无效/包名不符/证书不一致返回 false，调用方拒装。
         */
        fun verifySigner(context: Context, apk: File): Boolean {
            return try {
                val pm = context.packageManager
                val flags = android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES
                val archive = pm.getPackageArchiveInfo(apk.absolutePath, flags) ?: return false
                if (archive.packageName != context.packageName) return false
                val installed = pm.getPackageInfo(context.packageName, flags)
                val a = archive.signingInfo ?: return false
                val b = installed.signingInfo ?: return false
                certFingerprints(a) == certFingerprints(b)
            } catch (t: Throwable) {
                Log.w(TAG, "APK 签名校验异常: ${t.message}")
                false
            }
        }

        /** 签名证书 SHA-256 指纹集合（多签名取 apkContentsSigners，否则含轮换历史的 history） */
        private fun certFingerprints(si: android.content.pm.SigningInfo): Set<String> {
            val signers = if (si.hasMultipleSigners()) si.apkContentsSigners
                          else si.signingCertificateHistory
            val md = java.security.MessageDigest.getInstance("SHA-256")
            return signers.map { sig ->
                md.digest(sig.toByteArray()).joinToString("") { "%02x".format(it) }
            }.toSet()
        }
    }

    /** 安装结果回调（回调可能来自广播 receiver 线程，宿主需自行切主线程更新 UI） */
    interface Callback {
        /** 已提交安装会话，等待系统确认页 */
        fun onSessionCommitted()
        /** 引导用户开启"安装未知应用"（宿主 startActivity 后等待用户返回再重试） */
        fun onNeedUnknownSourcePermission()
        /** 安装发起/执行失败，宿主可 Toast */
        fun onFailed(message: String)
    }

    /** 本应用当前是否可发起安装（未开"安装未知应用"时为 false） */
    fun canInstall(): Boolean = context.packageManager.canRequestPackageInstalls()

    /** 引导用户到本应用的"安装未知应用"系统设置页 */
    fun openUnknownSourceSettings() {
        val i = Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES).apply {
            data = Uri.parse("package:${context.packageName}")
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        try {
            context.startActivity(i)
        } catch (t: Throwable) {
            // 个别 ROM 裁剪了该 action：兜底应用详情页
            try {
                context.startActivity(
                    Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS)
                        .setData(Uri.parse("package:${context.packageName}"))
                        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
            } catch (_: Throwable) {}
            Log.w(TAG, "打开未知源设置失败: ${t.message}")
        }
    }

    /**
     * 用下载好的 [apk] 发起安装。同步执行（读文件 + 写 session），
     * 建议在子线程调用；成功提交后系统安装确认页弹出。
     * session 生命周期：createSession 成功后全程 try/finally —— abort/abandon 与 close
     * 互斥，避免挂起会话残留或对已 commit 会话 abandon。
     */
    fun installSession(apk: File, callback: Callback) {
        if (!apk.exists()) {
            callback.onFailed("APK 文件不存在：${apk.absolutePath}")
            return
        }
        val installer = context.packageManager.packageInstaller
        var sessionId = -1
        var session: PackageInstaller.Session? = null
        try {
            val params = PackageInstaller.SessionParams(
                PackageInstaller.SessionParams.MODE_FULL_INSTALL
            )
            sessionId = installer.createSession(params)
            // openSession 之后一切异常都会 abandon 该 session（finally）
            val s = installer.openSession(sessionId)
            session = s
            s.openWrite("lanscreen_update", 0, apk.length()).use { out: OutputStream ->
                apk.inputStream().use { input ->
                    input.copyTo(out, bufferSize = 64 * 1024)
                }
            }
            // Android 14（targetSdk 35）：mutable PendingIntent 的 Intent 必须显式指定 package
            val statusIntent = Intent(ACTION_INSTALL_STATUS).setPackage(context.packageName)
            val flags = PendingIntent.FLAG_UPDATE_CURRENT or
                if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
            val statusReceiver = PendingIntent.getBroadcast(
                context, 0, statusIntent, flags)
            s.commit(statusReceiver.intentSender)
            // commit 成功：只 close，不走 abandon（finally 里用 committed 标记区分）
            s.close()
            session = null
            Log.i(TAG, "已提交安装会话 sessionId=$sessionId，等待系统状态广播")
            callback.onSessionCommitted()
        } catch (t: Throwable) {
            Log.e(TAG, "发起安装失败: ${t.javaClass.name}: ${t.message}", t)
            callback.onFailed(t.message ?: t.javaClass.simpleName)
        } finally {
            // 未 commit 成功的 session 必须销毁，避免系统残留挂起会话；
            // 已 close 的（session 已置 null）不再动。
            session?.let { try { it.abandon() } catch (_: Throwable) {} }
        }
    }

    /**
     * manifest 广播 receiver（AndroidManifest 静态注册）转发入口：
     * 解析 PackageInstaller 状态并交给 [Callback]。
     */
    fun handleStatusIntent(intent: Intent, callback: Callback) {
        val status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE)
        when (status) {
            PackageInstaller.STATUS_PENDING_USER_ACTION -> {
                // 用户未开"安装未知应用"或需要确认：EXTRA_INTENT 是系统给的确认页 Intent
                val confirm: Intent? =
                    if (Build.VERSION.SDK_INT >= 33) intent.getParcelableExtra(
                        Intent.EXTRA_INTENT, Intent::class.java)
                    else @Suppress("DEPRECATION") intent.getParcelableExtra(Intent.EXTRA_INTENT)
                if (confirm != null) {
                    try {
                        confirm.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                        context.startActivity(confirm)
                    } catch (t: Throwable) {
                        Log.e(TAG, "启动安装确认页失败: ${t.message}")
                        callback.onFailed("安装确认页启动失败: ${t.message}")
                        return
                    }
                }
                // 确认页弹出后等待用户操作；无 EXTRA_INTENT 视为异常失败
                if (confirm == null) callback.onFailed("安装状态缺失确认 Intent")
            }
            PackageInstaller.STATUS_SUCCESS -> Log.i(TAG, "安装成功")
            else -> {
                val msg = intent.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE)
                Log.e(TAG, "安装失败 status=$status msg=$msg")
                callback.onFailed(msg ?: "status=$status")
            }
        }
    }

    /** manifest 静态 receiver：收到状态广播后交宿主 Activity 处理（见 UpdateInstallRouter） */
    class StatusReceiver : BroadcastReceiver() {
        override fun onReceive(ctx: Context, intent: Intent) {
            UpdateInstallRouter.dispatch(ctx, intent)
        }
    }
}

/**
 * 宿主注册表：SettingsActivity / MainActivity 在 onStart 注册自己的 Callback，
 * 状态广播到达时路由给当前注册者（TV 单任务栈，同一时刻至多一个宿主关心安装状态）。
 */
object UpdateInstallRouter {
    private var cb: UpdateInstaller.Callback? = null

    fun register(callback: UpdateInstaller.Callback) { cb = callback }
    fun unregister(callback: UpdateInstaller.Callback) { if (cb === callback) cb = null }

    fun dispatch(context: Context, intent: Intent) {
        val c = cb ?: return
        UpdateInstaller(context).handleStatusIntent(intent, c)
    }
}
