package com.lanscreen.tv.security

import android.util.Log
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.EcKeys
import java.lang.ref.WeakReference
import java.security.KeyPair
import java.security.PrivateKey
import java.security.PublicKey

/**
 * 设备长期身份密钥 + 服务器指纹固定（TOFU，支持多台 PC）。
 * - TV 身份私钥 PKCS8 存 KeystoreAeadStore（AndroidKeyStore 主密钥加密）
 * - PC 指纹 SHA-256(identity_pub 65B)，首次人工确认后固定；不匹配硬阻断（协议 §2/§7.4）
 * - 每台 PC 以 server_id(hex) 为键独立保存指纹与 PSK；同时保留“上次连接”快捷键
 *
 * 失能策略（本类核心约束）：身份密钥初始化**绝不阻断配对**。
 * 读旧值失败 / 生成失败 → 依次回退；持久化失败 → 本次会话用内存密钥继续配对，
 * 仅标记 isEphemeral()，由配对页提示“本次配对不持久”。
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

        /**
         * 进程内身份密钥共享缓存。
         * 持久化失败时各 Activity 各自 new ServerPinStore 会生成不同密钥，
         * 导致刚配对成功、播放页立刻“指纹不匹配”。这里保证同一进程只有一个身份密钥。
         */
        @Volatile
        private var processIdentityPair: KeyPair? = null

        /** 进程级“本次配对不持久”标记（任一处持久化失败即置位，所有页面共享提示） */
        @Volatile
        private var processEphemeral = false

        /**
         * 进程级“当前活跃会话”注册槽（B3）：
         * - 注册：SessionController 构造时登记自己；
         * - 注销：close() 时反注册（仅当注册的仍是自己，避免误删后来者）；
         * - 触发：forgetPc() 清凭据时，若存活会话还在用它建立/维持的 PSK 连接，
         *   主动 disconnect 并清内存 resumeToken，防止旧会话用已作废的凭据继续握手/重连。
         * 单实例播放页模型下同一时刻最多一个活跃会话；多会话（理论不可能）保留最后一个。
         */
        @Volatile
        private var activeSession: WeakReference<SessionDisconnector>? = null

        /** 调用方主动断开：clear=true 额外清内存 resumeToken */
        internal fun disconnectActiveSession() {
            val s = activeSession?.get() ?: return
            try {
                s.onPairingCredentialsCleared()
            } catch (t: Throwable) {
                Log.w(TAG, "disconnectActiveSession: 断开存活会话失败 ${t.javaClass.name}: ${t.message}", t)
            }
        }
    }

    /**
     * B3：SessionController 对 forgetPc() 暴露的最小断开接口。
     * 注意：接口声明在 ServerPinStore 类体（companion 外），限定名是
     * ServerPinStore.SessionDisconnector（复核修复：放在 companion 内会让限定名变成
     * ServerPinStore.Companion.SessionDisconnector，调用方写法随之错位）。
     */
    interface SessionDisconnector {
        /** 清内存 resumeToken 并断开当前连接/重连计划（凭据已作废，不应继续用） */
        fun onPairingCredentialsCleared()
    }

    internal fun registerActiveSession(s: SessionDisconnector) {
        activeSession = WeakReference(s)
    }

    internal fun unregisterActiveSession(s: SessionDisconnector) {
        // 只清自己注册的槽位；后来的新会话不受影响
        if (activeSession?.get() === s) activeSession = null
    }

    // ---- TV 身份密钥 ----
    @Volatile
    private var cachedDeviceId: ByteArray? = null

    /** UI 用：本次配对能否持久（false → 提示“本次配对不持久”） */
    fun isEphemeral(): Boolean = processEphemeral || store.isEphemeralMasterKey()

    private fun markEphemeral(reason: String, t: Throwable? = null) {
        processEphemeral = true
        if (t != null) {
            Log.e(TAG, "持久化不可用（$reason）→ 本次配对不持久: ${t.javaClass.name}: ${t.message}", t)
        } else {
            Log.w(TAG, "持久化不可用（$reason）→ 本次配对不持久")
        }
    }

    /**
     * 身份密钥：读旧 → 生成 → 持久化；任何一步失败都不阻断配对。
     * 只有“密钥对完全生成不出来”才抛出（此时 ECDSA 握手在协议上无法进行）。
     */
    @Synchronized
    fun identityKeyPair(): KeyPair {
        processIdentityPair?.let { pair ->
            Log.i(TAG, "identityKeyPair: 命中进程内缓存")
            return pair
        }

        // ① 读旧值（读失败按“无旧密钥”处理，继续生成；不再抛给调用方）
        Log.i(TAG, "identityKeyPair: [1/3] 读旧值 getString($K_IDENTITY_PRIV) 开始")
        val privB64 = try {
            store.getString(K_IDENTITY_PRIV).also {
                Log.i(TAG, "identityKeyPair: [1/3] 读旧值成功 present=${it != null} b64Len=${it?.length ?: 0}")
            }
        } catch (t: Throwable) {
            Log.e(TAG, "identityKeyPair: [1/3] 读旧值失败 ${t.javaClass.name}: ${t.message}", t)
            markEphemeral("身份密钥读取失败", t)
            null
        }

        if (privB64 != null) {
            // ① b 恢复旧密钥对
            Log.i(TAG, "identityKeyPair: 旧私钥存在 → decodePkcs8 + 推导公钥 开始")
            try {
                val priv = Crypto.decodePrivateKeyPkcs8(java.util.Base64.getDecoder().decode(privB64))
                val kp = KeyPair(EcKeys.publicFromPrivate(priv), priv)
                processIdentityPair = kp
                Log.i(TAG, "identityKeyPair: 旧私钥恢复成功 alg=${priv.algorithm}")
                return kp
            } catch (t: Throwable) {
                // 旧私钥损坏/不可解析：继续生成新密钥（配对优先于身份连续性）
                Log.e(TAG, "identityKeyPair: 旧私钥恢复失败 ${t.javaClass.name}: ${t.message}，将重新生成", t)
            }
        }

        // ② 生成新对（Crypto 内部有 Provider/纯标量回退）
        Log.i(TAG, "identityKeyPair: [2/3] 生成新密钥对开始")
        val kp = try {
            Crypto.generateIdentityKeyPair().also {
                Log.i(
                    TAG,
                    "identityKeyPair: [2/3] 生成新对成功 path=${Crypto.lastGenerationPath} " +
                        "jce=${com.lanscreen.tv.proto.Jce.lastResolution} " +
                        "alg=${it.private.algorithm} privEncodedLen=${it.private.encoded?.size ?: -1}"
                )
            }
        } catch (t: Throwable) {
            Log.e(TAG, "identityKeyPair: [2/3] 生成新对失败（所有回退均失败）${t.javaClass.name}: ${t.message}", t)
            throw t
        }

        // ③ 持久化：失败绝不阻断配对（本次会话用内存密钥继续）
        Log.i(TAG, "identityKeyPair: [3/3] 写入 store putString 开始")
        try {
            val pkcs8 = Crypto.encodePrivateKeyPkcs8(kp.private)
            store.putString(K_IDENTITY_PRIV, java.util.Base64.getEncoder().encodeToString(pkcs8))
            if (store.isEphemeralMasterKey()) {
                markEphemeral("主密钥为进程内临时密钥")
            }
            Log.i(TAG, "identityKeyPair: [3/3] 写入 store 成功 pkcs8Len=${pkcs8.size} ephemeral=${isEphemeral()}")
        } catch (t: Throwable) {
            markEphemeral("身份密钥写入 store 失败", t)
            Log.w(TAG, "identityKeyPair: 身份密钥仅存于内存，配对可继续（本次配对不持久）")
        }

        processIdentityPair = kp
        return kp
    }

    /** device_id：读/写失败都退回本次会话的随机 ID，绝不阻断配对 */
    @Synchronized
    fun deviceId(): ByteArray {
        cachedDeviceId?.let { return it }
        var id: ByteArray? = null
        try {
            id = store.getBytes(K_DEVICE_ID)
            if (id == null || id.size != 16) {
                val generated = Crypto.randomId16()
                try {
                    store.putBytes(K_DEVICE_ID, generated)
                    Log.i(TAG, "deviceId: 已生成并持久化 ${Crypto.toHex(generated).take(8)}…")
                } catch (t: Throwable) {
                    markEphemeral("device_id 写入失败", t)
                    Log.w(TAG, "deviceId: 使用本次会话临时 ID（本次配对不持久）")
                }
                id = generated
            }
        } catch (t: Throwable) {
            markEphemeral("device_id 读取失败", t)
            id = Crypto.randomId16()
            Log.w(TAG, "deviceId: 读取失败 → 使用本次会话临时 ID")
        }
        val result = id ?: Crypto.randomId16()
        cachedDeviceId = result
        return result
    }

    // ---- PC 信任固定（多目标） ----
    /** 是否已固定某台 PC（任一） */
    fun hasPinnedPc(): Boolean = try {
        store.getString(K_LAST_PC_FP) != null
    } catch (t: Throwable) {
        markEphemeral("读取固定指纹失败", t)
        false
    }

    /** 是否已固定指定 server_id 对应的 PC */
    fun hasPinnedPc(serverIdHex: String): Boolean = try {
        store.getString(pcKey(serverIdHex, "fp")) != null
    } catch (t: Throwable) {
        markEphemeral("读取 PC 指纹失败", t)
        false
    }

    /** 固定 PC 指纹（TOFU 确认后调用）；写失败不阻断本次握手 */
    fun pinPc(serverId: ByteArray, fingerprint: ByteArray, alias: String) {
        val idHex = Crypto.toHex(serverId)
        try {
            store.putString(pcKey(idHex, "id"), idHex)
            store.putString(pcKey(idHex, "fp"), Crypto.toHex(fingerprint))
            store.putString(pcKey(idHex, "alias"), alias)
            store.putString(K_LAST_PC_ID, idHex)
            store.putString(K_LAST_PC_FP, Crypto.toHex(fingerprint))
            store.putString(K_LAST_PC_ALIAS, alias)
            Log.i(TAG, "pinPc: 已固定 serverId=${idHex.take(8)}… alias=$alias")
        } catch (t: Throwable) {
            markEphemeral("固定 PC 指纹失败", t)
        }
    }

    fun pinnedPcFingerprint(): ByteArray? = try {
        store.getString(K_LAST_PC_FP)?.let { Crypto.fromHex(it) }
    } catch (t: Throwable) {
        markEphemeral("读取上次 PC 指纹失败", t)
        null
    }

    fun pinnedPcFingerprint(serverIdHex: String): ByteArray? = try {
        store.getString(pcKey(serverIdHex, "fp"))?.let { Crypto.fromHex(it) }
    } catch (t: Throwable) {
        markEphemeral("读取指定 PC 指纹失败", t)
        null
    }

    fun pinnedPcId(): String? = try {
        store.getString(K_LAST_PC_ID)
    } catch (t: Throwable) {
        markEphemeral("读取上次 PC ID 失败", t)
        null
    }

    fun pinnedPcAlias(): String? = try {
        store.getString(K_LAST_PC_ALIAS)
    } catch (t: Throwable) {
        markEphemeral("读取上次 PC 别名失败", t)
        null
    }

    /** 保存 PC 派生 PSK（默认“上次连接”的 PC） */
    fun savePsk(psk: ByteArray) {
        try {
            store.putBytes(K_LAST_PSK, psk)
            val lastId = store.getString(K_LAST_PC_ID)
            if (lastId != null) store.putBytes(pcKey(lastId, "psk"), psk)
            Log.i(TAG, "savePsk: 已保存（lastId=${lastId?.take(8) ?: "-"}）")
        } catch (t: Throwable) {
            markEphemeral("保存 PSK 失败", t)
        }
    }

    /** 保存指定 PC 的 PSK（多 PC） */
    fun savePsk(psk: ByteArray, serverIdHex: String) {
        try {
            store.putBytes(pcKey(serverIdHex, "psk"), psk)
        } catch (t: Throwable) {
            markEphemeral("保存指定 PC PSK 失败", t)
        }
        savePsk(psk)
    }

    fun loadPsk(): ByteArray? = try {
        store.getBytes(K_LAST_PSK)
    } catch (t: Throwable) {
        markEphemeral("读取 PSK 失败", t)
        null
    }

    fun loadPsk(serverIdHex: String): ByteArray? = try {
        store.getBytes(pcKey(serverIdHex, "psk")) ?: store.getBytes(K_LAST_PSK)
    } catch (t: Throwable) {
        markEphemeral("读取指定 PC PSK 失败", t)
        null
    }

    /**
     * 忘记所有电脑：清指纹/PSK（TV 身份密钥保留）。
     * B3：清除时若进程内还有存活会话（SessionController），主动断开并清其内存
     * resumeToken —— 否则该会话会用刚被清掉的 PSK/token 继续重连，"清除后不再意外
     * 拉起旧配对/旧凭据"就无从谈起。
     */
    fun forgetPc() {
        try {
            store.remove(K_LAST_PC_ID)
            store.remove(K_LAST_PC_FP)
            store.remove(K_LAST_PC_ALIAS)
            store.remove(K_LAST_PSK)
            // 清理所有 pc.* 条目
            for (id in store.keysWithPrefix("pc.")) {
                store.remove(id)
            }
            Log.i(TAG, "forgetPc: 已清除全部配对记录")
        } catch (t: Throwable) {
            Log.e(TAG, "forgetPc: 清除失败 ${t.javaClass.name}: ${t.message}", t)
        } finally {
            // 即使持久层清理部分失败，也要断开持有这些凭据的会话（finally 保证不跳过）
            disconnectActiveSession()
        }
    }
}
