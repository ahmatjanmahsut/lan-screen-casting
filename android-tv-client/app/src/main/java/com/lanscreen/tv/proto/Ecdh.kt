package com.lanscreen.tv.proto

import java.security.PrivateKey
import java.security.PublicKey
import java.security.SecureRandom
import javax.crypto.KeyAgreement

/**
 * P-256 ECDH 临时密钥协商（每连接一次）。
 * shared = ECDH(eph_privC, eph_pubS) = ECDH(eph_privS, eph_pubC)
 */
object Ecdh {

    fun generateEphemeral(): java.security.KeyPair = Crypto.generateIdentityKeyPair()

    fun sharedSecret(ephPriv: PrivateKey, peerEphPub: PublicKey): ByteArray {
        val ka = KeyAgreement.getInstance("ECDH")
        ka.init(ephPriv)
        ka.doPhase(peerEphPub, true)
        return ka.generateSecret()
    }

    /** 16B 随机 nonce */
    fun randomNonce(): ByteArray {
        val b = ByteArray(16)
        SecureRandom().nextBytes(b)
        return b
    }
}
