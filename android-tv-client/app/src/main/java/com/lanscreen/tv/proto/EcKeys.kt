package com.lanscreen.tv.proto

import java.security.PrivateKey
import java.security.PublicKey
import java.security.interfaces.ECPublicKey
import java.security.spec.ECPoint
import java.security.spec.ECPublicKeySpec

/**
 * 公钥私钥关系辅助：从 PKCS8 EC 私钥推导对应公钥。
 * JDK 的 PKCS8 ECPrivateKey 不直接给公钥，这里用仿射群运算由 d 推导公钥点 Q = d·G。
 */
object EcKeys {

    fun publicFromPrivate(priv: PrivateKey): PublicKey {
        // 1) 拿到参数与 d
        val ecPriv = priv as java.security.interfaces.ECPrivateKey
        val params = ecPriv.params
        val d = ecPriv.s
        val g: ECPoint = params.generator
        val h = params.cofactor

        // 2) P-256 仿射标量乘（double-and-add，仅本地启动时运行一次，非时序敏感路径）
        val p: java.math.BigInteger = (params.curve.field as java.security.spec.ECFieldFp).p
        val a = params.curve.a

        var point: ECPoint = ECPoint.POINT_INFINITY
        var addend: ECPoint = g
        var k = d
        while (k.signum() > 0) {
            if (k.testBit(0)) point = ecAdd(point, addend, a, p)
            addend = ecDouble(addend, a, p)
            k = k.shiftRight(1)
        }
        // 公钥 = h·Q（P-256 h=1，直接返回 Q）
        val q = if (h == 1) point else {
            var r = point
            var i = 1
            while (i < h) { r = ecAdd(r, point, a, p); i++ }
            r
        }
        val spec = ECPublicKeySpec(q, params)
        // 注意：必须走 Jce 解析的软件 KeyFactory。AndroidKeyStore 的 KeyFactory SPI 对普通
        // EC spec 一律抛 InvalidKeySpecException，会让身份密钥生成整条链路失败（见 Jce 注释）。
        return Jce.ecKeyFactory().generatePublic(spec)
    }

    private fun ecAdd(p1: ECPoint, p2: ECPoint, a: java.math.BigInteger, p: java.math.BigInteger): ECPoint {
        if (p1 == ECPoint.POINT_INFINITY) return p2
        if (p2 == ECPoint.POINT_INFINITY) return p1
        val (x1, y1) = p1.affineX to p1.affineY
        val (x2, y2) = p2.affineX to p2.affineY
        if (x1 == x2) {
            return if (y1 == y2 && y1.signum() != 0) ecDouble(p1, a, p) else ECPoint.POINT_INFINITY
        }
        // (y2-y1)/(x2-x1) mod p
        val slope = y2.subtract(y1).multiply(x2.subtract(x1).modInverse(p)).mod(p)
        val x3 = slope.multiply(slope).subtract(x1).subtract(x2).mod(p)
        val y3 = slope.multiply(x1.subtract(x3)).subtract(y1).mod(p)
        return ECPoint(x3, y3)
    }

    private fun ecDouble(pt: ECPoint, a: java.math.BigInteger, p: java.math.BigInteger): ECPoint {
        if (pt == ECPoint.POINT_INFINITY || pt.affineY.signum() == 0) return ECPoint.POINT_INFINITY
        val x = pt.affineX
        val y = pt.affineY
        // λ = (3x² + a) / (2y) mod p
        val slope = x.multiply(x).multiply(java.math.BigInteger.valueOf(3)).add(a)
            .multiply(y.shiftLeft(1).modInverse(p)).mod(p)
        val x3 = slope.multiply(slope).subtract(x.shiftLeft(1)).mod(p)
        val y3 = slope.multiply(x.subtract(x3)).subtract(y).mod(p)
        return ECPoint(x3, y3)
    }
}
