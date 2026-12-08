package com.lanscreen.tv.security

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Log
import com.lanscreen.tv.proto.Crypto
import java.io.File
import java.security.KeyStore
import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * AndroidKeyStore 主密钥 + 自实现 AES-256-GCM 私有文件存储。
 * 替代已弃用的 androidx.security:security-crypto（架构决策 #9）。
 * - 主密钥别名 lanscreen-master，AES-256-GCM，AndroidKeyStore 内生成不可导出
 * - AAD = "LanScreen-Store-v1"
 * - 密钥失效（KeyPermanentlyInvalidated/清库/恢复出厂）→ 删除 store.bin，调用方要求重配对
 */
class KeystoreAeadStore(context: Context) {

    private val storeFile: File = File(context.filesDir, "secure/store.bin")

    companion object {
        private const val TAG = "KeystoreAeadStore"
        private const val KEYSTORE = "AndroidKeyStore"
        private const val MASTER_ALIAS = "lanscreen-master"
        private const val AAD = "LanScreen-Store-v1"
        private const val GCM_BITS = 128

        /**
         * 进程内单例：entries 缓存与临时主密钥都必须在同一实例上，
         * 否则多个 Activity 各自 new 一份会互相覆盖写入 / 生成不同临时密钥。
         */
        @Volatile
        private var sharedInstance: KeystoreAeadStore? = null

        fun getInstance(context: Context): KeystoreAeadStore =
            sharedInstance ?: synchronized(this) {
                sharedInstance ?: KeystoreAeadStore(context.applicationContext)
                    .also { sharedInstance = it }
            }
    }

    init {
        storeFile.parentFile?.mkdirs()
    }

    /** 主密钥是否退化为“仅本进程有效”的临时密钥（重启后已写数据不可读） */
    @Volatile private var ephemeralMasterKey = false
    @Volatile private var tempMasterKey: SecretKey? = null

    fun isEphemeralMasterKey(): Boolean = ephemeralMasterKey

    /** 取主密钥（不存在则生成）；AndroidKeyStore 不可用时降级为软件生成密钥；
     *  软件密钥也不可用时退化为进程内临时密钥（仅当次进程有效，不再写盘）。 */
    private fun masterKey(): SecretKey {
        Log.i(TAG, "masterKey: 进入（AndroidKeyStore alias=$MASTER_ALIAS）")
        // ① AndroidKeyStore
        try {
            val ks = KeyStore.getInstance(KEYSTORE).apply { load(null) }
            (ks.getKey(MASTER_ALIAS, null) as? SecretKey)?.let {
                Log.i(TAG, "masterKey: AndroidKeyStore 命中已有主密钥")
                return it
            }
            Log.i(TAG, "masterKey: AndroidKeyStore 未命中 → 生成新 AES-256-GCM 主密钥")
            val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, KEYSTORE)
            gen.init(
                KeyGenParameterSpec.Builder(
                    MASTER_ALIAS,
                    KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT
                )
                    .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                    .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                    .setKeySize(256)
                    .setRandomizedEncryptionRequired(true)
                    .build()
            )
            return gen.generateKey().also { Log.i(TAG, "masterKey: AndroidKeyStore 主密钥生成成功 alg=${it.algorithm}") }
        } catch (t: Throwable) {
            // 注意必须接 Throwable：部分 ROM 抛的是 Error（ExceptionInInitializerError / NoClassDefFoundError），
            // 原先只 catch Exception 会直接漏成崩溃。
            Log.w(
                TAG,
                "masterKey: AndroidKeyStore 失败 → 进入软件密钥降级；异常=${t.javaClass.name}: ${t.message}",
                t
            )
        }
        // ② 软件密钥文件 files/secure/software.key（权限 600）
        try {
            return getOrCreateSoftwareKey().also {
                Log.w(TAG, "masterKey: 降级分支已生效（software.key，alg=${it.algorithm}）")
            }
        } catch (t: Throwable) {
            Log.e(TAG, "masterKey: 软件密钥同样失败 ${t.javaClass.name}: ${t.message}", t)
        }
        // ③ 进程内临时密钥：绝不阻断配对；数据只保存在内存，不再写盘（重启即失，UI 提示“本次配对不持久”）
        tempMasterKey?.let { return it }
        Log.e(TAG, "masterKey: 降级为进程内临时主密钥（仅本次运行有效，本次配对不持久）")
        val key = SecretKeySpec(ByteArray(32).also { java.security.SecureRandom().nextBytes(it) }, "AES")
        tempMasterKey = key
        ephemeralMasterKey = true
        return key
    }

    /** 软件密钥降级方案：生成随机密钥并保存到私有文件（权限 600） */
    private fun getOrCreateSoftwareKey(): SecretKey {
        val keyFile = File(storeFile.parentFile, "software.key")
        if (keyFile.exists()) {
            val keyBytes = keyFile.readBytes()
            if (keyBytes.size == 32) {
                Log.i(TAG, "getOrCreateSoftwareKey: 复用已有 software.key")
                return SecretKeySpec(keyBytes, "AES")
            }
            Log.w(TAG, "getOrCreateSoftwareKey: software.key 长度非法 size=${keyBytes.size}，将重建")
        }
        val keyBytes = ByteArray(32).also { java.security.SecureRandom().nextBytes(it) }
        keyFile.writeBytes(keyBytes)
        // 设置文件权限为仅应用可读写（600）
        try {
            keyFile.setReadable(false, false)
            keyFile.setReadable(true, true)
            keyFile.setWritable(false, false)
            keyFile.setWritable(true, true)
            Log.i(TAG, "getOrCreateSoftwareKey: 已写入 ${keyFile.absolutePath}（尝试 chmod 600）")
        } catch (t: Throwable) {
            Log.w(TAG, "getOrCreateSoftwareKey: chmod 600 失败 ${t.javaClass.name}: ${t.message}")
        }
        return SecretKeySpec(keyBytes, "AES")
    }

    private fun newNonce(): ByteArray = ByteArray(12).also { java.security.SecureRandom().nextBytes(it) }

    /** 明文 → 加密文件。AAD 绑定版本串。 */
    private fun encryptToFile(plaintext: ByteArray) {
        Log.i(TAG, "encryptToFile: 开始写入 ${storeFile.absolutePath}（明文 ${plaintext.size}B）")
        try {
            val key = masterKey()
            if (ephemeralMasterKey) {
                // 临时主密钥无法跨进程解密：写盘只会留下不可读的垃圾文件
                Log.w(TAG, "encryptToFile: 当前为进程内临时主密钥 → 跳过写盘（仅内存保存）")
                return
            }
            val nonce = newNonce()
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            // ★ AndroidKeyStore 主密钥以 setRandomizedEncryptionRequired(true) 生成时，
            //   禁止调用方自带 IV（会抛 InvalidAlgorithmParameterException: Caller-provided IV not permitted）。
            //   正确做法：init 不传 IV，由 Keystore 生成随机 IV，再用 cipher.iv 落盘。
            cipher.init(Cipher.ENCRYPT_MODE, key)
            cipher.updateAAD(AAD.toByteArray(Charsets.UTF_8))
            val ct = cipher.doFinal(plaintext)
            val iv = cipher.iv
            check(iv != null && iv.size == 12) { "AES-GCM IV 长度非法: ${iv?.size}" }
            // 文件格式：12B IV || 密文||tag（与旧格式兼容，解密仍读前 12B 作为 IV）
            val out = ByteArray(12 + ct.size)
            System.arraycopy(iv, 0, out, 0, 12)
            System.arraycopy(ct, 0, out, 12, ct.size)
            val tmp = File(storeFile.parentFile, storeFile.name + ".tmp")
            tmp.writeBytes(out)
            if (!tmp.renameTo(storeFile)) {
                // Windows 模拟器/部分文件系统 renameTo 失败 → 拷贝覆盖
                storeFile.writeBytes(tmp.readBytes())
                tmp.delete()
            }
            Log.i(TAG, "encryptToFile: 写入完成 ${out.size}B exists=${storeFile.exists()}")
        } catch (t: Throwable) {
            Log.e(TAG, "encryptToFile: 写入失败 ${t.javaClass.name}: ${t.message}", t)
            throw t
        }
    }

    @Volatile private var loadFailed = false

    /** 是否因密钥失效/文件损坏导致读取失败（调用方据此提示“需重新配对”） */
    fun hadLoadFailure(): Boolean = loadFailed

    /** 读文件 → 明文；损坏/密钥失效返回 null */
    private fun decryptFromFile(): ByteArray? {
        if (!storeFile.exists()) {
            Log.i(TAG, "decryptFromFile: $storeFile 不存在 → 返回 null（读路径不触碰主密钥）")
            return null
        }
        return try {
            val blob = storeFile.readBytes()
            if (blob.size < 12 + 16) { loadFailed = true; return null }
            val nonce = blob.copyOfRange(0, 12)
            val ct = blob.copyOfRange(12, blob.size)
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.DECRYPT_MODE, masterKey(), javax.crypto.spec.GCMParameterSpec(GCM_BITS, nonce))
            cipher.updateAAD(AAD.toByteArray(Charsets.UTF_8))
            cipher.doFinal(ct)
        } catch (e: AEADBadTagException) {
            // 密钥失效或文件被篡改 → 清除凭据，并标记需重新配对
            loadFailed = true
            Log.e(TAG, "decryptFromFile: AEAD 校验失败（密钥失效或文件损坏）→ 清除凭据", e)
            wipe()
            null
        } catch (t: Throwable) {
            // 其它错误（KeyPermanentlyInvalidated / Provider 异常等）同样视为凭据不可用，且必须留痕
            loadFailed = true
            Log.e(TAG, "decryptFromFile: 解密失败 ${t.javaClass.name}: ${t.message} → 视为凭据不可用", t)
            null
        }
    }

    // ---- 序列化结构：简单按行 K1=base64(V1) 存储（值内无换行，base64 安全）----
    private val entries = LinkedHashMap<String, String>()
    private var loaded = false

    private fun loadLocked() {
        if (loaded) return
        loaded = true
        val bytes = decryptFromFile() ?: return
        String(bytes, Charsets.UTF_8).lineSequence().forEach { line ->
            val i = line.indexOf('=')
            if (i > 0) entries[line.substring(0, i)] = line.substring(i + 1)
        }
    }

    @Synchronized
    fun getString(key: String): String? {
        loadLocked()
        return entries[key]
    }

    @Synchronized
    fun putString(key: String, value: String) {
        loadLocked()
        entries[key] = value
        persistLocked()
    }

    @Synchronized
    fun remove(key: String) {
        loadLocked()
        entries.remove(key)
        persistLocked()
    }

    @Synchronized
    fun getBytes(key: String): ByteArray? = getString(key)?.let { Crypto.fromHex(it) }

    @Synchronized
    fun putBytes(key: String, value: ByteArray) = putString(key, Crypto.toHex(value))

    /** 返回所有以指定前缀开头的键（用于批量清理多 PC 条目） */
    @Synchronized
    fun keysWithPrefix(prefix: String): List<String> {
        loadLocked()
        return entries.keys.filter { it.startsWith(prefix) }
    }

    private fun persistLocked() {
        if (ephemeralMasterKey) {
            Log.w(TAG, "persistLocked: 临时主密钥模式 → 仅保留内存，不写盘")
            return
        }
        val sb = StringBuilder()
        for ((k, v) in entries) sb.append(k).append('=').append(v).append('\n')
        encryptToFile(sb.toString().toByteArray(Charsets.UTF_8))
    }

    /** 密钥失效/用户要求时清除全部凭据（同步，可安全地从 decryptFromFile 内重入） */
    @Synchronized
    fun wipe() {
        try { storeFile.delete() } catch (_: Exception) {}
        // 明文密钥材料（base64 私钥、PSK hex）随 map 清空脱离引用
        entries.clear()
        loaded = true
    }
}
