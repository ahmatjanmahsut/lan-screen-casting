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
    }

    init {
        storeFile.parentFile?.mkdirs()
    }

    /** 取主密钥（不存在则生成）；AndroidKeyStore 不可用时降级为软件生成密钥 */
    private fun masterKey(): SecretKey {
        Log.i(TAG, "masterKey: 进入（AndroidKeyStore alias=$MASTER_ALIAS）")
        return try {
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
            gen.generateKey().also { Log.i(TAG, "masterKey: AndroidKeyStore 主密钥生成成功 alg=${it.algorithm}") }
        } catch (e: Exception) {
            // AndroidKeyStore 在某些设备（如 OPPO ColorOS）上可能不可用或行为异常
            // 降级：生成软件密钥并持久化到文件（安全性略低，但保证功能可用）
            Log.w(
                TAG,
                "masterKey: AndroidKeyStore 失败 → 进入软件密钥降级；异常=${e.javaClass.name}: ${e.message}",
                e
            )
            try {
                getOrCreateSoftwareKey().also {
                    Log.w(TAG, "masterKey: 降级分支已生效（software.key，alg=${it.algorithm}）")
                }
            } catch (e2: Exception) {
                Log.e(TAG, "masterKey: 降级分支同样失败 ${e2.javaClass.name}: ${e2.message}", e2)
                throw e2
            }
        }
    }

    /** 软件密钥降级方案：生成随机密钥并保存到私有文件（权限 600） */
    private fun getOrCreateSoftwareKey(): SecretKey {
        val keyFile = File(storeFile.parentFile, "software.key")
        if (keyFile.exists()) {
            val keyBytes = keyFile.readBytes()
            if (keyBytes.size == 32) {
                return javax.crypto.spec.SecretKeySpec(keyBytes, "AES")
            }
        }
        val keyBytes = ByteArray(32).also { java.security.SecureRandom().nextBytes(it) }
        keyFile.writeBytes(keyBytes)
        // 设置文件权限为仅应用可读写（600）
        try {
            keyFile.setReadable(false, false)
            keyFile.setReadable(true, true)
            keyFile.setWritable(false, false)
            keyFile.setWritable(true, true)
        } catch (_: Exception) {}
        return javax.crypto.spec.SecretKeySpec(keyBytes, "AES")
    }

    private fun newNonce(): ByteArray = ByteArray(12).also { java.security.SecureRandom().nextBytes(it) }

    /** 明文 → 加密文件。AAD 绑定版本串。 */
    private fun encryptToFile(plaintext: ByteArray) {
        Log.i(TAG, "encryptToFile: 开始写入 ${storeFile.absolutePath}（明文 ${plaintext.size}B）")
        val key = masterKey()
        val nonce = newNonce()
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key, javax.crypto.spec.GCMParameterSpec(GCM_BITS, nonce))
        cipher.updateAAD(AAD.toByteArray(Charsets.UTF_8))
        val ct = cipher.doFinal(plaintext)
        // 文件格式：12B nonce || 密文||tag
        val out = ByteArray(12 + ct.size)
        System.arraycopy(nonce, 0, out, 0, 12)
        System.arraycopy(ct, 0, out, 12, ct.size)
        val tmp = File(storeFile.parentFile, storeFile.name + ".tmp")
        tmp.writeBytes(out)
        if (!tmp.renameTo(storeFile)) {
            // Windows 模拟器/部分文件系统 renameTo 失败 → 拷贝覆盖
            storeFile.writeBytes(tmp.readBytes())
            tmp.delete()
        }
        Log.i(TAG, "encryptToFile: 写入完成 ${out.size}B exists=${storeFile.exists()}")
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
            wipe()
            null
        } catch (e: Exception) {
            // 其它错误（KeyPermanentlyInvalidated 等）同样视为凭据不可用，不能静默吞掉
            loadFailed = true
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
