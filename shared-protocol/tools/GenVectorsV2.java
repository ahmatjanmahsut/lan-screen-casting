import java.io.ByteArrayOutputStream;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.security.spec.*;
import java.util.*;
import javax.crypto.Cipher;
import javax.crypto.KeyAgreement;
import javax.crypto.Mac;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * LanScreen 传输协议 V2 一致性向量参考生成器（只用 JDK 标准 JCA，无第三方依赖）。
 *
 * 与 GenVectors.java（V1）并列、互不覆盖：本类只写 vectors/v2/*.json。
 * 规则（docs/protocol-v2-contract.md）：
 * - transcript 前缀仍为 "LanScreen/1"，其中 u16 proto = 会话协商版本（V2 为 2）。
 * - 会话密钥 HKDF info = "LanScreen-Session-v2"，长度 208B（前 144B 布局同 V1，144..176 fecKey，176..180 fecSalt）。
 * - V2 控制/媒体/反馈头 version=2（HELLO/HELLO_ACK 例外：帧头仍写 1，版本经 TLV 0x0001/0x0002 协商）。
 * - V2 媒体 GCM：AAD 为 24B 头且 flags 字节掩掉 bit3 RETRANSMIT（aad[3] &= ~0x08）。
 *
 * 用法：javac -encoding UTF-8 -d <out> GenVectors.java GenVectorsV2.java
 *       java -cp <out> GenVectorsV2 <仓库内 shared-protocol/vectors 路径>
 */
public final class GenVectorsV2 {
    static byte[] hex(String s) {
        byte[] out = new byte[s.length() / 2];
        for (int i = 0; i < out.length; i++) out[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        return out;
    }
    static String hex(byte[] b) {
        StringBuilder sb = new StringBuilder(b.length * 2);
        for (byte x : b) sb.append(String.format("%02x", x & 0xff));
        return sb.toString();
    }
    static void u8(ByteArrayOutputStream o, int v) { o.write(v & 0xff); }
    static void u16(ByteArrayOutputStream o, int v) { o.write(v & 0xff); o.write((v >>> 8) & 0xff); }
    static void u32(ByteArrayOutputStream o, long v) { for (int i = 0; i < 4; i++) o.write((int) (v >>> (8 * i)) & 0xff); }
    static void u64(ByteArrayOutputStream o, long v) { for (int i = 0; i < 8; i++) o.write((int) (v >>> (8 * i)) & 0xff); }
    static void i16(ByteArrayOutputStream o, int v) { u16(o, v & 0xffff); }
    static byte[] cat(byte[]... parts) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (byte[] p : parts) o.writeBytes(p);
        return o.toByteArray();
    }
    static byte[] repeat(int n, int v) { byte[] b = new byte[n]; Arrays.fill(b, (byte) v); return b; }
    static byte[] leU64(long v) { ByteArrayOutputStream o = new ByteArrayOutputStream(); u64(o, v); return o.toByteArray(); }
    static byte[] leU16(int v) { ByteArrayOutputStream o = new ByteArrayOutputStream(); u16(o, v); return o.toByteArray(); }

    static byte[] tlv(int tag, byte[] val) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, tag); u16(o, val.length); o.writeBytes(val);
        return o.toByteArray();
    }
    static byte[] tlvU8(int t, int v) { return tlv(t, new byte[]{(byte) (v & 0xff)}); }
    static byte[] tlvU16(int t, int v) { return tlv(t, leU16(v)); }
    static byte[] tlvU32(int t, long v) { ByteArrayOutputStream o = new ByteArrayOutputStream(); u32(o, v); return tlv(t, o.toByteArray()); }
    static byte[] tlvU64(int t, long v) { ByteArrayOutputStream o = new ByteArrayOutputStream(); u64(o, v); return tlv(t, o.toByteArray()); }
    static byte[] tlvStr(int t, String s) { return tlv(t, s.getBytes(StandardCharsets.UTF_8)); }

    static byte[] sha256(byte[] d) throws Exception { return MessageDigest.getInstance("SHA-256").digest(d); }
    static byte[] hmac(byte[] k, byte[] d) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256"); mac.init(new SecretKeySpec(k, "HmacSHA256")); return mac.doFinal(d);
    }
    static byte[] hkdf(byte[] ikm, byte[] salt, byte[] info, int length) throws Exception {
        if (salt == null || salt.length == 0) salt = new byte[32];
        byte[] prk = hmac(salt, ikm);
        ByteArrayOutputStream okm = new ByteArrayOutputStream();
        byte[] prev = new byte[0];
        for (int c = 1; okm.size() < length; c++) {
            prev = hmac(prk, cat(prev, info, new byte[]{(byte) c}));
            okm.write(prev, 0, Math.min(prev.length, length - okm.size()));
        }
        return okm.toByteArray();
    }
    static byte[] aesGcmEncrypt(byte[] key, byte[] nonce, byte[] aad, byte[] pt) throws Exception {
        Cipher c = Cipher.getInstance("AES/GCM/NoPadding");
        c.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, nonce));
        c.updateAAD(aad);
        return c.doFinal(pt);
    }

    static final byte[] TEST_KEY = repeat(32, 0x3A);
    static final byte[] TEST_SALT = new byte[]{0x11, 0x22, 0x33, 0x44};

    static byte[] controlHeader(int version, int type, int bodyLen, long seq, int flags, int status) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, 0x4C53); u8(o, version); u8(o, type); u32(o, bodyLen); u32(o, seq);
        u8(o, flags); u8(o, 0); u16(o, status);
        return o.toByteArray();
    }
    static byte[] controlPlain(int version, int type, byte[] body) {
        return cat(controlHeader(version, type, body.length, 0, 0, 0), body);
    }
    static byte[] controlSealed(int version, int type, byte[] body, long seq) throws Exception {
        byte[] h = controlHeader(version, type, body.length + 16, seq, 1, 0);
        byte[] sealed = aesGcmEncrypt(TEST_KEY, cat(TEST_SALT, leU64(seq)), h, body);
        return cat(h, sealed);
    }

    static byte[] mediaHeaderV2(int flags, long sessionTag, long packetSeq, long frameId, int fragIndex, int fragCount, long sendTsUs, int ver) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, 0x5653); u8(o, ver); u8(o, flags); u32(o, sessionTag); u32(o, packetSeq);
        u32(o, frameId); u16(o, fragIndex); u16(o, fragCount); u32(o, sendTsUs);
        return o.toByteArray();
    }

    // ---- GF(256) 与 Cauchy（与契约 §5.2 完全一致）----
    static int gfMul(int a, int b) {
        int r = 0, aa = a & 0xff, bb = b & 0xff;
        for (int i = 0; i < 8; i++) {
            if ((bb & 1) != 0) r ^= aa;
            bb >>>= 1;
            aa <<= 1;
            if ((aa & 0x100) != 0) aa ^= 0x11d;
        }
        return r & 0xff;
    }
    static int gfPow(int a, int e) {
        int r = 1, base = a & 0xff, ee = e;
        while (ee > 0) {
            if ((ee & 1) != 0) r = gfMul(r, base);
            base = gfMul(base, base);
            ee >>= 1;
        }
        return r;
    }
    static int gfInv(int a) { return a == 0 ? 0 : gfPow(a, 254); }
    static int cauchyCoeff(int p, int j) { return gfInv(p ^ (128 + j)); }

    static void write(Path path, String content) throws Exception {
        Files.createDirectories(path.getParent());
        Files.write(path, content.getBytes(StandardCharsets.UTF_8));
        System.out.println("wrote " + path + " (" + content.getBytes(StandardCharsets.UTF_8).length + " B)");
    }

    static String fixed(String key) throws Exception {
        String s = Files.readString(Paths.get("shared-protocol/vectors/handshake.json"), StandardCharsets.UTF_8);
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"" + key + "\":\\s*\"([0-9a-f]+)\"").matcher(s);
        if (!m.find()) throw new IllegalStateException("missing key " + key);
        return m.group(1);
    }

    public static void main(String[] args) throws Exception {
        Path root = Paths.get(args.length > 0 ? args[0] : "shared-protocol/vectors");
        Path outDir = root.getFileName().toString().equals("v2") ? root : root.resolve("v2");

        for (int a = 1; a < 256; a++) if (gfMul(a, gfInv(a)) != 1) throw new IllegalStateException("GF inv self-check failed for " + a);
        if (!hex(hkdf(repeat(22, 0x0b), hex("000102030405060708090a0b0c"), hex("f0f1f2f3f4f5f6f7f8f9"), 42))
                .equals("3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865")) {
            throw new IllegalStateException("HKDF self-check failed");
        }

        // ---------- 1. handshake_v2.json ----------
        String sEphPriv = fixed("server_eph_private"), sEphPub = fixed("server_eph_pub");
        String dEphPub = fixed("device_eph_pub"), dEphPriv = fixed("device_eph_private");
        String serverId = fixed("server_id"), deviceId = fixed("device_id");
        String sIdPub = fixed("server_identity_pub"), dIdPub = fixed("device_identity_pub");
        String nonceS = fixed("server_nonce"), nonceC = fixed("device_nonce"), nonceC2 = fixed("auth_nonce_c2");

        AlgorithmParameters ap = AlgorithmParameters.getInstance("EC");
        ap.init(new ECGenParameterSpec("secp256r1"));
        ECParameterSpec params = ap.getParameterSpec(ECParameterSpec.class);
        KeyFactory kf = KeyFactory.getInstance("EC");
        PrivateKey sPriv = kf.generatePrivate(new ECPrivateKeySpec(new BigInteger(1, hex(sEphPriv)), params));
        String dHex = dEphPub;
        PublicKey dPub = kf.generatePublic(new ECPublicKeySpec(
                new ECPoint(new BigInteger(1, hex(dHex.substring(2, 66))), new BigInteger(1, hex(dHex.substring(66, 130)))), params));
        KeyAgreement ka = KeyAgreement.getInstance("ECDH");
        ka.init(sPriv); ka.doPhase(dPub, true);
        byte[] shared = ka.generateSecret();

        byte[] trIn = cat("LanScreen/1".getBytes(StandardCharsets.US_ASCII), leU16(2), hex(serverId), hex(deviceId),
                hex(sIdPub), hex(dIdPub), hex(sEphPub), hex(dEphPub), hex(nonceS), hex(nonceC), new byte[]{1});
        byte[] tr = sha256(trIn);
        long codeNum = ((tr[0] & 0xffL) << 24 | (tr[1] & 0xffL) << 16 | (tr[2] & 0xffL) << 8 | (tr[3] & 0xffL)) % 1000000L;
        String code = String.format("%06d", codeNum);

        byte[] pairingSecret = hkdf(shared, tr, "LanScreen-PSK-v1".getBytes(StandardCharsets.US_ASCII), 32);
        byte[] storedPsk = repeat(32, 0x5A);
        byte[] combined = hkdf(cat(storedPsk, pairingSecret), tr, "LanScreen-PSK-Combine-v1".getBytes(StandardCharsets.US_ASCII), 32);
        byte[] pairM = hkdf(combined, tr, "LanScreen-Pair-v1".getBytes(StandardCharsets.US_ASCII), 72);
        byte[] sessM = hkdf(combined, cat(hex(nonceC), hex(nonceS)), "LanScreen-Session-v2".getBytes(StandardCharsets.US_ASCII), 208);
        byte[] pairBody = cat(tlv(0x0003, repeat(16, 0x01)), tlvStr(0x0004, "客厅电视"), tlvU8(0x000E, 1));
        byte[] resBody = cat(tlv(0x0003, repeat(16, 0x02)), tlvStr(0x0004, "PC-ABC123"), tlvU8(0x000B, 1));
        byte[] proofC = hmac(combined, cat("LSPAIR1/client".getBytes(StandardCharsets.US_ASCII), tr, new byte[]{0x03}, leU16(pairBody.length), pairBody));
        byte[] proofS = hmac(combined, cat("LSPAIR1/server".getBytes(StandardCharsets.US_ASCII), tr, new byte[]{0x04}, leU16(resBody.length), resBody));
        byte[] proofAuth = hmac(combined, cat("LSAUTH1".getBytes(StandardCharsets.US_ASCII), hex(deviceId), hex(nonceC2), hex(nonceS)));

        StringBuilder hs = new StringBuilder();
        hs.append("{\n  \"spec_version\": 2,\n");
        hs.append("  \"note\": \"LanScreen V2 会话密钥与 transcript 向量（proto=2，Session-v2 HKDF 208B）。HELLO/HELLO_ACK 头 version 仍为 1。\",\n");
        hs.append("  \"inputs\": {\n");
        hs.append("    \"proto\": 2, \"server_id\": \"").append(serverId).append("\", \"device_id\": \"").append(deviceId).append("\",\n");
        hs.append("    \"server_identity_pub\": \"").append(sIdPub).append("\", \"device_identity_pub\": \"").append(dIdPub).append("\",\n");
        hs.append("    \"server_eph_pub\": \"").append(sEphPub).append("\", \"device_eph_pub\": \"").append(dEphPub).append("\",\n");
        hs.append("    \"server_eph_private\": \"").append(sEphPriv).append("\", \"device_eph_private\": \"").append(dEphPriv).append("\",\n");
        hs.append("    \"server_nonce\": \"").append(nonceS).append("\", \"device_nonce\": \"").append(nonceC).append("\", \"auth_nonce_c2\": \"").append(nonceC2).append("\",\n");
        hs.append("    \"pairing_policy\": 1\n  },\n");
        hs.append("  \"shared_secret\": \"").append(hex(shared)).append("\", \"stored_psk\": \"").append(hex(storedPsk)).append("\",\n");
        hs.append("  \"expected\": {\n");
        hs.append("    \"transcript\": \"").append(hex(tr)).append("\", \"code\": \"").append(code).append("\",\n");
        hs.append("    \"pairing_secret\": \"").append(hex(pairingSecret)).append("\", \"combined_psk\": \"").append(hex(combined)).append("\",\n");
        hs.append("    \"pair_key_c2s\": \"").append(hex(Arrays.copyOfRange(pairM, 0, 32))).append("\", \"pair_key_s2c\": \"").append(hex(Arrays.copyOfRange(pairM, 32, 64))).append("\",\n");
        hs.append("    \"pair_salt_c2s\": \"").append(hex(Arrays.copyOfRange(pairM, 64, 68))).append("\", \"pair_salt_s2c\": \"").append(hex(Arrays.copyOfRange(pairM, 68, 72))).append("\",\n");
        String[] names = {"session_ctrl_key_c2s","session_ctrl_key_s2c","session_video_key","session_audio_key",
                "session_ctrl_salt_c2s","session_ctrl_salt_s2c","session_video_salt","session_audio_salt"};
        int[][] ranges = {{0,32},{32,64},{64,96},{96,128},{128,132},{132,136},{136,140},{140,144}};
        for (int i = 0; i < names.length; i++) {
            hs.append("    \"").append(names[i]).append("\": \"").append(hex(Arrays.copyOfRange(sessM, ranges[i][0], ranges[i][1]))).append("\",\n");
        }
        hs.append("    \"session_fec_key\": \"").append(hex(Arrays.copyOfRange(sessM, 144, 176))).append("\",\n");
        hs.append("    \"session_fec_salt\": \"").append(hex(Arrays.copyOfRange(sessM, 176, 180))).append("\",\n");
        hs.append("    \"session_material_208_hex\": \"").append(hex(sessM)).append("\",\n");
        hs.append("    \"pair_confirm_body_no_proof\": \"").append(hex(pairBody)).append("\",\n");
        hs.append("    \"pair_result_body_no_proof\": \"").append(hex(resBody)).append("\",\n");
        hs.append("    \"proof_c\": \"").append(hex(proofC)).append("\", \"proof_s\": \"").append(hex(proofS)).append("\", \"proof_auth\": \"").append(hex(proofAuth)).append("\"\n");
        hs.append("  }\n}\n");
        write(outDir.resolve("handshake_v2.json"), hs.toString());

        // ---------- 2. control_frames_v2.json ----------
        List<String[]> frames = new ArrayList<>();
        byte[] helloBody = cat(tlvU16(0x0001, 1), tlvU16(0x0002, 2), tlv(0x0003, hex(deviceId)), tlvU16(0x0015, 47822));
        frames.add(new String[]{"hello_v2_client_proto_max_2", "1", "false", "0", hex(controlPlain(1, 1, helloBody)), hex(helloBody)});
        byte[] ackBody = cat(tlvU16(0x0001, 1), tlvU16(0x0002, 2), tlv(0x0003, hex(serverId)), tlvU16(0x001F, 47824));
        frames.add(new String[]{"hello_ack_v2_server_proto_max_2", "2", "false", "0", hex(controlPlain(1, 2, ackBody)), hex(ackBody)});
        byte[] scV2 = cat(tlvU8(0x0020, 2), tlvU16(0x0021, 1920), tlvU16(0x0022, 1080), tlvU8(0x0023, 60),
                tlvU32(0x0024, 16000), tlvU16(0x0076, 200));
        frames.add(new String[]{"stream_config_stats_interval_200", "16", "true", "1", hex(controlSealed(2, 0x10, scV2, 1)), hex(scV2)});
        byte[] scAckV2 = cat(tlvU8(0x0020, 2), tlvU16(0x0021, 1920), tlvU16(0x0022, 1080), tlvU8(0x0023, 30),
                tlvU32(0x0024, 4000), tlvU16(0x0076, 200), tlvU8(0x0079, 2));
        frames.add(new String[]{"stream_config_ack_qos_degrade_fps", "17", "true", "2", hex(controlSealed(2, 0x11, scAckV2, 2)), hex(scAckV2)});
        byte[] ssV2 = cat(tlvU32(0x0011, 99), tlvU8(0x0020, 1), tlvU16(0x0021, 1280), tlvU16(0x0022, 720),
                tlvU8(0x0023, 24), tlvU32(0x0024, 2000), tlvU16(0x0076, 200), tlvU8(0x0079, 3));
        frames.add(new String[]{"stream_start_qos_degrade_resolution", "18", "true", "3", hex(controlSealed(2, 0x12, ssV2, 3)), hex(ssV2)});
        byte[] pingB = tlvU64(0x0072, 1111);
        frames.add(new String[]{"ping_encrypted_v2", "32", "true", "4", hex(controlSealed(2, 0x20, pingB, 4)), hex(pingB)});

        StringBuilder cf = new StringBuilder("{\n  \"spec_version\": 2,\n  \"key\": \"").append(hex(TEST_KEY)).append("\", \"salt\": \"").append(hex(TEST_SALT)).append("\", \"frames\": [\n");
        for (int i = 0; i < frames.size(); i++) {
            String[] f = frames.get(i);
            cf.append("    {\"name\": \"").append(f[0]).append("\", \"type\": ").append(f[1]).append(", \"encrypted\": ").append(f[2])
                    .append(", \"seq\": ").append(f[3]).append(", \"hex\": \"").append(f[4]).append("\", \"plaintext_hex\": \"").append(f[5]).append("\"}");
            cf.append(i + 1 == frames.size() ? "\n" : ",\n");
        }
        cf.append("  ]\n}\n");
        write(outDir.resolve("control_frames_v2.json"), cf.toString());

        // ---------- 3. media_packets_v2.json ----------
        byte[] videoKey = repeat(32, 0x51);
        byte[] videoSalt = new byte[]{0x61, 0x62, 0x63, 0x64};
        StringBuilder mp = new StringBuilder("{\n  \"spec_version\": 2,\n");
        byte[] mf = new byte[2500];
        for (int i = 0; i < mf.length; i++) mf[i] = (byte) (i * 7 + 3);
        int fc = (mf.length + 1159) / 1160;
        mp.append("  \"fragment_cases\": [\n    {\n      \"name\": \"fragment_2500_v2_h264\", \"version\": 2,\n");
        mp.append("      \"session_tag\": 7, \"first_seq\": 100, \"frame_id\": 55, \"payload_type\": 1, \"extra_flags\": 1, \"send_ts_us\": 123456,\n");
        mp.append("      \"frame_hex\": \"").append(hex(mf)).append("\", \"fragments\": [\n");
        for (int i = 0; i < fc; i++) {
            int off = i * 1160, len = Math.min(1160, mf.length - off);
            mp.append("        {\"packet_seq\": ").append(100 + i).append(", \"frag_index\": ").append(i)
                    .append(", \"frag_count\": ").append(fc).append(", \"marker\": ").append(i + 1 == fc)
                    .append(", \"payload_hex\": \"").append(hex(Arrays.copyOfRange(mf, off, off + len))).append("\"}");
            mp.append(i + 1 == fc ? "\n" : ",\n");
        }
        mp.append("      ]\n    }\n  ],\n");

        byte[] plain = new byte[300];
        for (int i = 0; i < plain.length; i++) plain[i] = (byte) (0xA0 + (i % 16));
        long pseq = 4242L;
        int flags = 0x01 | (1 << 5);
        byte[] hOrig = mediaHeaderV2(flags | 0x10, 77, pseq, 10, 0, 1, 1000, 2);
        byte[] sealed = aesGcmEncrypt(videoKey, cat(videoSalt, leU64(pseq)), hOrig, plain);
        byte[] dgOrig = cat(hOrig, sealed);
        int flagsRtx = flags | 0x10 | 0x08;
        byte[] hRtxWire = mediaHeaderV2(flagsRtx, 77, pseq, 10, 0, 1, 1000, 2);
        byte[] hRtxAad = mediaHeaderV2(flagsRtx & ~0x08, 77, pseq, 10, 0, 1, 1000, 2);
        byte[] sealedRtx = aesGcmEncrypt(videoKey, cat(videoSalt, leU64(pseq)), hRtxAad, plain);
        byte[] dgRtx = cat(hRtxWire, sealedRtx);
        if (!Arrays.equals(sealed, sealedRtx)) throw new IllegalStateException("AAD mask self-check failed");

        int fecFlags = 0x80 | (1 << 5);
        byte[] parityPayloadDummy = cat(new byte[]{1, 4, 1, 0, 0, 0, 3, 0, 16, 0, 16, 0}, repeat(16, 0x5C));
        byte[] fecH = mediaHeaderV2(fecFlags, 77, 500, 10, 0, 3, 2000, 2);
        mp.append("  \"sealed_cases\": [\n    {\n");
        mp.append("      \"name\": \"sealed_v2_keyframe\", \"key\": \"").append(hex(videoKey)).append("\", \"salt\": \"").append(hex(videoSalt)).append("\",\n");
        mp.append("      \"session_tag\": 77, \"packet_seq\": 4242, \"frame_id\": 10, \"version\": 2,\n");
        mp.append("      \"flags\": ").append(flags).append(", \"frag_index\": 0, \"frag_count\": 1, \"send_ts_us\": 1000,\n");
        mp.append("      \"plaintext_hex\": \"").append(hex(plain)).append("\",\n");
        mp.append("      \"datagram_hex\": \"").append(hex(dgOrig)).append("\",\n");
        mp.append("      \"retransmit_datagram_hex\": \"").append(hex(dgRtx)).append("\",\n");
        mp.append("      \"retransmit_aad_hex\": \"").append(hex(hOrig)).append("\"\n");
        mp.append("    }\n  ],\n");
        mp.append("  \"fec_packet_case\": {\n");
        mp.append("    \"name\": \"fec_parity_plaintext_v2\", \"datagram_hex\": \"").append(hex(cat(fecH, parityPayloadDummy))).append("\",\n");
        mp.append("    \"header_flags_byte\": ").append(fecFlags).append("\n");
        mp.append("  }\n}\n");
        write(outDir.resolve("media_packets_v2.json"), mp.toString());

        // ---------- 4. feedback_packets_v2.json ----------
        StringBuilder fb = new StringBuilder("{\n  \"spec_version\": 2,\n  \"key\": \"").append(hex(TEST_KEY)).append("\", \"cases\": [\n");
        List<String> fRows = new ArrayList<>();
        fRows.add(fbRow("nack_v2", 1, 2, 287454020L, 9, 777, new byte[]{0x05, 0x08}, 0, null));
        fRows.add(fbRow("keyframe_req_v2", 2, 2, 5, 1, 42, new byte[0], 2, null));
        ByteArrayOutputStream sf = new ByteArrayOutputStream();
        u16(sf, 45); u32(sf, 12); u32(sf, 255); u16(sf, 23); i16(sf, -7); u16(sf, 8); u16(sf, 2);
        fRows.add(fbRow("stats_fast_v2", 3, 2, 77, 100, 888, sf.toByteArray(), 0,
                "{\"loss_permille\": 45, \"interval_lost\": 12, \"interval_recv\": 255, \"jitter_scaled\": 23, \"trend_delay_ms\": -7, \"decode_ms_avg\": 8, \"buffer_frames\": 2}"));
        ByteArrayOutputStream sf2 = new ByteArrayOutputStream();
        u16(sf2, 120); u32(sf2, 6); u32(sf2, 44); u16(sf2, 50); i16(sf2, 55); u16(sf2, 18); u16(sf2, 3);
        fRows.add(fbRow("stats_fast_v2_overuse", 3, 2, 77, 101, 889, sf2.toByteArray(), 0, null));
        fRows.add(fbRow("stats_fast_v1_empty", 3, 1, 77, 102, 0, new byte[0], 0, null));
        for (int i = 0; i < fRows.size(); i++) {
            fb.append("    ").append(fRows.get(i)).append(i + 1 == fRows.size() ? "\n" : ",\n");
        }
        fb.append("  ]\n}\n");
        write(outDir.resolve("feedback_packets_v2.json"), fb.toString());

        // ---------- 5. fec_cases.json ----------
        StringBuilder fcJson = new StringBuilder("{\n  \"spec_version\": 2,\n");
        StringBuilder gf = new StringBuilder("  \"gf_cases\": [\n");
        int[][] gPairs = {{1, 1}, {2, 3}, {0x53, 0xCA}, {0xFF, 0x01}, {7, 19}, {0x80, 0x02}, {255, 254}, {128, 3}};
        for (int i = 0; i < gPairs.length; i++) {
            int a = gPairs[i][0], b = gPairs[i][1];
            gf.append("    {\"a\": ").append(a).append(", \"b\": ").append(b).append(", \"mul\": ").append(gfMul(a, b))
                    .append(", \"inv_a\": ").append(gfInv(a)).append(", \"pow_a_7\": ").append(gfPow(a, 7)).append("}");
            gf.append(i + 1 == gPairs.length ? "\n" : ",\n");
        }
        gf.append("  ],\n");
        fcJson.append(gf);

        StringBuilder cc = new StringBuilder("  \"cauchy_coeffs\": {\n    \"k\": 4, \"m\": 2, \"rows\": [\n");
        for (int p = 0; p < 2; p++) {
            StringBuilder r = new StringBuilder("      [");
            for (int j = 0; j < 4; j++) r.append(cauchyCoeff(p, j)).append(j < 3 ? ", " : "");
            r.append("]");
            cc.append(r).append(p < 1 ? ",\n" : "\n");
        }
        cc.append("    ]\n  },\n");
        fcJson.append(cc);

        int k = 4, m = 3, shardLen = 32, lastShardLen = 21, baseFrag = 10, totalFragCount = 7;
        byte[][] in = new byte[k][];
        for (int j = 0; j < k; j++) {
            byte[] row = new byte[shardLen];
            int realLen = (j == k - 1) ? lastShardLen : shardLen;
            for (int t = 0; t < realLen; t++) row[t] = (byte) ((j * 37 + t * 11 + 5) & 0xff);
            in[j] = row;
        }
        byte[][] parity = new byte[m][shardLen];
        for (int p = 0; p < m; p++) {
            for (int j = 0; j < k; j++) {
                int c = cauchyCoeff(p, j);
                for (int t = 0; t < shardLen; t++) parity[p][t] ^= gfMul(c, in[j][t] & 0xff);
            }
        }
        StringBuilder enc = new StringBuilder("  \"encode_cases\": [\n    {\n");
        enc.append("      \"name\": \"k4_m3_partial_tail\", \"k\": 4, \"m\": 3, \"baseFrag\": 10, \"totalFragCount\": 7,\n");
        enc.append("      \"shardLen\": 32, \"lastShardLen\": 21, \"data_hex\": [\n");
        for (int j = 0; j < k; j++) {
            int realLen = (j == k - 1) ? lastShardLen : shardLen;
            enc.append("        \"").append(hex(Arrays.copyOf(in[j], realLen))).append("\"").append(j < k - 1 ? ",\n" : "\n");
        }
        enc.append("      ],\n      \"parity_hex\": [\n");
        for (int p = 0; p < m; p++) enc.append("        \"").append(hex(parity[p])).append("\"").append(p < m - 1 ? ",\n" : "\n");
        enc.append("      ],\n      \"packet_payload_hex\": [\n");
        for (int p = 0; p < m; p++) {
            ByteArrayOutputStream pp = new ByteArrayOutputStream();
            u8(pp, 1); u8(pp, k); u8(pp, m); u8(pp, 0);
            u16(pp, baseFrag); u16(pp, totalFragCount); u16(pp, shardLen); u16(pp, lastShardLen);
            pp.writeBytes(parity[p]);
            enc.append("        \"").append(hex(pp.toByteArray())).append("\"").append(p < m - 1 ? ",\n" : "\n");
        }
        enc.append("      ]\n    }\n  ],\n");
        fcJson.append(enc);

        StringBuilder rec = new StringBuilder("  \"recover_cases\": [\n");
        int[][] combos = {
                {0, 1, 4, 5}, // 丢数据片 2、3（用 p0,p1 恢复）
                {1, 2, 4, 5},
                {0, 3, 5, 6},
                {4, 5, 6, 0},
                {1, 3, 4, 5},
        };
        // 第一组：数据 0,1 齐 + parity 0,1（丢数据 2、3）—— combos[0] 数据 0,1 + parity 4-4=0,5-4=1 ✓
        String[] namesR = {"lost_2_and_3_recover_by_p0_p1", "data_1_2_plus_p0_p1", "mixed_four_shards_0_3_p1_p2", "all_parity_plus_data0", "data_1_3_parity_0_1"};
        for (int c = 0; c < combos.length; c++) {
            int[] rows = combos[c];
            rec.append("    {\n      \"name\": \"").append(namesR[c]).append("\", \"row_indices\": [");
            for (int i = 0; i < rows.length; i++) rec.append(rows[i]).append(i < rows.length - 1 ? ", " : "");
            rec.append("], \"shard_hex_list\": [");
            for (int i = 0; i < rows.length; i++) {
                byte[] sh = rows[i] < k ? in[rows[i]] : parity[rows[i] - k];
                rec.append("\"").append(hex(sh)).append("\"").append(i < rows.length - 1 ? ", " : "");
            }
            rec.append("], \"expected_data_hex\": [");
            for (int j = 0; j < k; j++) {
                int realLen = (j == k - 1) ? lastShardLen : shardLen;
                rec.append("\"").append(hex(Arrays.copyOf(in[j], realLen))).append("\"").append(j < k - 1 ? ", " : "");
            }
            rec.append("]\n    }").append(c + 1 < combos.length ? ",\n" : "\n");
        }
        rec.append("  ]\n}\n");
        fcJson.append(rec);
        write(outDir.resolve("fec_cases.json"), fcJson.toString());

        // ---------- 6. timestamp_wrap.json ----------
        long[] seq32 = {0xFFFFFFF0L, 0xFFFFFFFEL, 5L, 100L, 0x100000L, 50L, 70L, 0xFFFFFFFFL, 3L};
        StringBuilder tw = new StringBuilder("{\n  \"spec_version\": 2,\n  \"seq_u32\": [");
        long epoch = 0, prevRaw = -1;
        StringBuilder exp = new StringBuilder();
        for (int i = 0; i < seq32.length; i++) {
            long v = seq32[i] & 0xffffffffL;
            tw.append(v).append(i < seq32.length - 1 ? ", " : "");
            if (prevRaw >= 0) {
                long diffUnsigned = (prevRaw - v) & 0xffffffffL;
                if (v < prevRaw && diffUnsigned > 0x80000000L) epoch += 0x100000000L;
            }
            prevRaw = v;
            exp.append(epoch + v).append(i < seq32.length - 1 ? ", " : "");
        }
        tw.append("],\n  \"expected_u64\": [").append(exp).append("]\n}\n");
        write(outDir.resolve("timestamp_wrap.json"), tw.toString());
        System.out.println("V2 向量生成完成（自检全部通过）");
    }

    static String fbRow(String name, int type, int ver, long tag, long fseq, long fid, byte[] payload, int reason, String extra) throws Exception {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, 0x4C46); u8(o, ver); u8(o, type); u32(o, tag); u32(o, fseq); u32(o, fid);
        u16(o, payload.length); u16(o, reason); o.writeBytes(payload);
        byte[] mac = hmac(TEST_KEY, o.toByteArray());
        o.write(mac, 0, 8);
        return "{\"name\": \"" + name + "\", \"type\": " + type + ", \"version\": " + ver
                + ", \"session_tag\": " + tag + ", \"feedback_seq\": " + fseq + ", \"frame_id\": " + fid
                + ", \"reason\": " + reason + ", \"bitmap_hex\": \"" + hex(payload) + "\", \"datagram_hex\": \"" + hex(o.toByteArray()) + "\""
                + (extra != null ? ", \"payload_fields\": " + extra : "") + "}";
    }
}
