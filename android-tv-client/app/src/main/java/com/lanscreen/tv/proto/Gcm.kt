package com.lanscreen.tv.proto

import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * AES-256-GCM 加解密（控制通道与媒体通道共用）。
 * nonce = 4B dirSalt || u64(seq) LE（12B）；tag 128bit；AAD 调用方传入（控制帧 16B 头 / 媒体包 24B 头）。
 */
object Gcm {

    const val TAG_BITS = 128
    const val NONCE_LEN = 12

    /** 加密：返回 密文||tag */
    fun encrypt(key: ByteArray, nonce: ByteArray, aad: ByteArray, plaintext: ByteArray): ByteArray {
        require(key.size == 32) { "AES-256 密钥应为 32B" }
        require(nonce.size == NONCE_LEN) { "GCM nonce 应为 12B" }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, SecretKeySpec(key, "AES"), GCMParameterSpec(TAG_BITS, nonce))
        if (aad.isNotEmpty()) cipher.updateAAD(aad)
        return cipher.doFinal(plaintext)   // Java GCM 输出已含 16B tag
    }

    /** 解密：输入 密文||tag；失败抛 AEADBadTagException（调用方按丢弃处理） */
    fun decrypt(key: ByteArray, nonce: ByteArray, aad: ByteArray, ciphertextWithTag: ByteArray): ByteArray {
        require(key.size == 32) { "AES-256 密钥应为 32B" }
        require(nonce.size == NONCE_LEN) { "GCM nonce 应为 12B" }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, SecretKeySpec(key, "AES"), GCMParameterSpec(TAG_BITS, nonce))
        if (aad.isNotEmpty()) cipher.updateAAD(aad)
        return cipher.doFinal(ciphertextWithTag)
    }
}
