package com.lanscreen.tv.security

import android.util.Log
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.EcKeys
import java.security.KeyPair
import java.security.PrivateKey
import java.security.PublicKey

/**
 * 设备长期身份密钥 + 服务器指纹固定（TOFU，支持多台 PC）。
 * - TV 身份私钥 PKCS8 存 KeystoreAeadStore（AndroidKeyStore 主密钥加密）
 * - PC 指纹 SHA-256(identity_pub 65B)，首次人工确认后固定；不匹配硬阻断（协议 §2/§7.4）
 * - 每台 PC 以 server_id(hex) 为键独立保存指纹与 PSK；同时保留“上次连接”快捷键
 */
class ServerPinStore(private val store: KeystoreAeadStore) {

    companion object {
        private const val TAG = "ServerPinStore"
        private const val K_IDENTITY_PRIV = "identity.priv.pkcs8"
        private const val K_DEVICE_ID = "device.id"
        private const val K_LAST_PC_ID = "last.pc.id"
        private const val K_LAST_PC_FP = "last.pc.fp"
        private const val K_LAST_PC_ALIAS = "last.pc.alias"
        private const val K_LAST_PSK = "last.psk"
        // 多 PC：pc.<idhex>.fp / .psk / .alias
        private fun pcKey(idHex: String, suffix: String) = "pc.$idHex.$suffix"
    }

    // ---- TV 身份密钥 ----
    @Volatile
    private var cachedPair: KeyPair? = null

    @Synchronized
    fun identityKeyPair(): KeyPair {
        cachedPair?.let {
            Log.i(TAG, "identityKeyPair: 命中内存缓存")
            return it
        }
        val kp: KeyPair
        // ① 读旧值
        Log.i(TAG, "identityKeyPair: [1/3] 读旧值 getString($K_IDENTITY_PRIV) 开始")
        val privB64 = try {
            store.getString(K_IDENTITY_PRIV).also {
                Log.i(TAG, "identityKeyPair: [1/3] 读旧值成功 present=${it != null} b64Len=${it?.length ?: 0}")
            }
        } catch (t: Throwable) {
            Log.e(TAG, "identityKeyPair: [1/3] 读旧值失败 ${t.javaClass.name}: ${t.message}", t)
            throw t
        }
        if (privB64 != null) {
            // ① b 恢复旧密钥对
            Log.i(TAG, "identityKeyPair: 旧私钥存在 → decodePkcs8 + 推导公钥 开始")
            try {
                val priv = Crypto.decodePrivateKeyPkcs8(java.util.Base64.getDecoder().decode(privB64))
                kp = KeyPair(EcKeys.publicFromPrivate(priv), priv)
                Log.i(TAG, "identityKeyPair: 旧私钥恢复成功")
            } catch (t: Throwable) {
                Log.e(TAG, "identityKeyPair: 旧私钥恢复失败 ${t.javaClass.name}: ${t.message}", t)
                throw t
            }
        } else {
            // ② 生成新对
            Log.i(TAG, "identityKeyPair: [2/3] 无旧密钥 → generateIdentityKeyPair 开始")
            kp = try {
                Crypto.generateIdentityKeyPair().also {
                    Log.i(TAG, "identityKeyPair: [2/3] 生成新对成功 alg=${it.private.algorithm} privEncodedLen=${it.private.encoded?.size ?: -1}")
                }
            } catch (t: Throwable) {
                Log.e(TAG, "identityKeyPair: [2/3] 生成新对失败 ${t.javaClass.name}: ${t.message}", t)
                throw t
            }
            // ③ 写入 store
            Log.i(TAG, "identityKeyPair: [3/3] 写入 store putString 开始")
            try {
                val pkcs8 = Crypto.encodePrivateKeyPkcs8(kp.private)
                store.putString(K_IDENTITY_PRIV, java.util.Base64.getEncoder().encodeToString(pkcs8))
                Log.i(TAG, "identityKeyPair: [3/3] 写入 store 成功 pkcs8Len=${pkcs8.size}")
            } catch (t: Throwable) {
                Log.e(TAG, "identityKeyPair: [3/3] 写入 store 失败 ${t.javaClass.name}: ${t.message}", t)
                throw t
            }
        }
        cachedPair = kp
        return kp
    }

    @Synchronized
    fun deviceId(): ByteArray {
        var id = store.getBytes(K_DEVICE_ID)
        if (id == null || id.size != 16) {
            id = Crypto.randomId16()
            store.putBytes(K_DEVICE_ID, id)
        }
        return id
    }

    // ---- PC 信任固定（多目标） ----
    /** 是否已固定某台 PC（任一） */
    fun hasPinnedPc(): Boolean = store.getString(K_LAST_PC_FP) != null

    /** 是否已固定指定 server_id 对应的 PC */
    fun hasPinnedPc(serverIdHex: String): Boolean = store.getString(pcKey(serverIdHex, "fp")) != null

    /** 固定 PC 指纹（TOFU 确认后调用） */
    fun pinPc(serverId: ByteArray, fingerprint: ByteArray, alias: String) {
        val idHex = Crypto.toHex(serverId)
        store.putString(pcKey(idHex, "id"), idHex)
        store.putString(pcKey(idHex, "fp"), Crypto.toHex(fingerprint))
        store.putString(pcKey(idHex, "alias"), alias)
        store.putString(K_LAST_PC_ID, idHex)
        store.putString(K_LAST_PC_FP, Crypto.toHex(fingerprint))
        store.putString(K_LAST_PC_ALIAS, alias)
    }

    fun pinnedPcFingerprint(): ByteArray? = store.getString(K_LAST_PC_FP)?.let { Crypto.fromHex(it) }
    fun pinnedPcFingerprint(serverIdHex: String): ByteArray? =
        store.getString(pcKey(serverIdHex, "fp"))?.let { Crypto.fromHex(it) }
    fun pinnedPcId(): String? = store.getString(K_LAST_PC_ID)
    fun pinnedPcAlias(): String? = store.getString(K_LAST_PC_ALIAS)

    /** 保存 PC 派生 PSK（默认“上次连接”的 PC） */
    fun savePsk(psk: ByteArray) {
        store.putBytes(K_LAST_PSK, psk)
        val lastId = store.getString(K_LAST_PC_ID)
        if (lastId != null) store.putBytes(pcKey(lastId, "psk"), psk)
    }

    /** 保存指定 PC 的 PSK（多 PC） */
    fun savePsk(psk: ByteArray, serverIdHex: String) {
        store.putBytes(pcKey(serverIdHex, "psk"), psk)
        savePsk(psk)
    }

    fun loadPsk(): ByteArray? = store.getBytes(K_LAST_PSK)
    fun loadPsk(serverIdHex: String): ByteArray? =
        store.getBytes(pcKey(serverIdHex, "psk")) ?: store.getBytes(K_LAST_PSK)

    /** 忘记所有电脑：清指纹/PSK（TV 身份密钥保留） */
    fun forgetPc() {
        store.remove(K_LAST_PC_ID)
        store.remove(K_LAST_PC_FP)
        store.remove(K_LAST_PC_ALIAS)
        store.remove(K_LAST_PSK)
        // 清理所有 pc.* 条目
        for (id in store.keysWithPrefix("pc.")) {
            store.remove(id)
        }
    }
}
