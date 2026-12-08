import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.security.spec.*;
import java.util.*;
import javax.crypto.*;
import javax.crypto.spec.*;

/**
 * LanScreen 协议向量的参考生成器（JDK 17+，无第三方依赖）。
 *
 * 这是规范的第三份独立实现：只用 JCA 的 SHA-256/HMAC/AES-GCM/ECDH/ECDSA，
 * 手写 TLV 与控制/媒体/反馈/发现头，输出 vectors/*.json 供 C++ 与 Kotlin 做 conformance。
 * 生成前先自检 RFC 5869 Test Case 1，失败立即退出。
 *
 * 用法：java GenVectors <输出目录>
 */
public final class GenVectors {

    // ---------- 基础工具 ----------

    static byte[] hex(String s) {
        byte[] out = new byte[s.length() / 2];
        for (int i = 0; i < out.length; i++)
            out[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        return out;
    }

    static String hex(byte[] b) {
        StringBuilder sb = new StringBuilder(b.length * 2);
        for (byte x : b) sb.append(String.format("%02x", x));
        return sb.toString();
    }

    static void u8(ByteArrayOutputStream o, int v) { o.write(v & 0xFF); }

    static void u16(ByteArrayOutputStream o, int v) {
        o.write(v & 0xFF);
        o.write((v >>> 8) & 0xFF);
    }

    static void i16(ByteArrayOutputStream o, int v) { u16(o, v & 0xFFFF); }

    static void u32(ByteArrayOutputStream o, long v) {
        for (int i = 0; i < 4; i++) o.write((int) ((v >>> (8 * i)) & 0xFF));
    }

    static void i32(ByteArrayOutputStream o, int v) { u32(o, v & 0xFFFFFFFFL); }

    static void u64(ByteArrayOutputStream o, long v) {
        for (int i = 0; i < 8; i++) o.write((int) ((v >>> (8 * i)) & 0xFF));
    }

    static void raw(ByteArrayOutputStream o, byte[] b) { o.writeBytes(b); }

    static void text(ByteArrayOutputStream o, String s) { o.writeBytes(s.getBytes(StandardCharsets.UTF_8)); }

    static byte[] tlv(int tag, byte[] value) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, tag);
        u16(o, value.length);
        raw(o, value);
        return o.toByteArray();
    }

    static byte[] tlvU8(int tag, int v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u8(o, v);
        return tlv(tag, o.toByteArray());
    }

    static byte[] tlvU16(int tag, int v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, v);
        return tlv(tag, o.toByteArray());
    }

    static byte[] tlvU32(int tag, long v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u32(o, v);
        return tlv(tag, o.toByteArray());
    }

    static byte[] tlvU64(int tag, long v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u64(o, v);
        return tlv(tag, o.toByteArray());
    }

    static byte[] tlvI32(int tag, int v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        i32(o, v);
        return tlv(tag, o.toByteArray());
    }

    static byte[] tlvStr(int tag, String v) { return tlv(tag, v.getBytes(StandardCharsets.UTF_8)); }

    static byte[] cat(byte[]... parts) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (byte[] p : parts) o.writeBytes(p);
        return o.toByteArray();
    }

    // ---------- 密码学 ----------

    static byte[] sha256(byte[] data) throws Exception {
        return MessageDigest.getInstance("SHA-256").digest(data);
    }

    static byte[] hmac(byte[] key, byte[] data) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        return mac.doFinal(data);
    }

    static byte[] hkdf(byte[] ikm, byte[] salt, byte[] info, int length) throws Exception {
        if (salt == null || salt.length == 0) salt = new byte[32];
        byte[] prk = hmac(salt, ikm);
        ByteArrayOutputStream okm = new ByteArrayOutputStream();
        byte[] prev = new byte[0];
        int counter = 1;
        while (okm.size() < length) {
            prev = hmac(prk, cat(prev, info, new byte[]{(byte) counter}));
            int take = Math.min(prev.length, length - okm.size());
            okm.write(prev, 0, take);
            counter++;
        }
        return okm.toByteArray();
    }

    static byte[] aesGcmEncrypt(byte[] key, byte[] nonce, byte[] aad, byte[] plaintext) throws Exception {
        Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
        cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, nonce));
        cipher.updateAAD(aad);
        return cipher.doFinal(plaintext);  // 密文 || tag
    }

    static final byte[] TEST_KEY = repeat(32, 0x3A);
    static final byte[] TEST_SALT = new byte[]{0x11, 0x22, 0x33, 0x44};

    static byte[] repeat(int n, int value) {
        byte[] out = new byte[n];
        Arrays.fill(out, (byte) value);
        return out;
    }

    // ---------- 控制帧 ----------

    static final int CONTROL_MAGIC = 0x4C53;

    static byte[] controlHeader(int type, int bodyLen, long seq, int flags, int status) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, CONTROL_MAGIC);
        u8(o, 1);
        u8(o, type);
        u32(o, bodyLen);
        u32(o, seq);
        u8(o, flags);
        u8(o, 0);
        u16(o, status);
        return o.toByteArray();
    }

    static byte[] controlPlain(int type, byte[] body) {
        return cat(controlHeader(type, body.length, 0, 0, 0), body);
    }

    static byte[] controlSealed(int type, byte[] body, long seq) throws Exception {
        byte[] header = controlHeader(type, body.length + 16, seq, 1, 0);
        byte[] nonce = cat(TEST_SALT, leU64(seq));
        byte[] sealed = aesGcmEncrypt(TEST_KEY, nonce, header, body);
        return cat(header, sealed);
    }

    static byte[] leU64(long v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u64(o, v);
        return o.toByteArray();
    }

    // ---------- 消息编码（与 spec/protocol.md §5 的 tag 升序一致） ----------

    static byte[] hello() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0001, 1));
        raw(o, tlvU16(0x0002, 1));
        raw(o, tlv(0x0003, repeat(16, 0x11)));
        raw(o, tlv(0x0008, pub(0x21)));
        raw(o, tlv(0x0009, repeat(16, 0x31)));
        raw(o, tlvU16(0x0015, 47822));
        raw(o, tlv(0x001C, pub(0x41)));
        return o.toByteArray();
    }

    static byte[] helloAck() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0001, 1));
        raw(o, tlvU16(0x0002, 1));
        raw(o, tlv(0x0003, repeat(16, 0x51)));
        raw(o, tlv(0x0008, pub(0x61)));
        raw(o, tlv(0x0009, repeat(16, 0x71)));
        raw(o, tlvU8(0x000D, 2));
        raw(o, tlv(0x001C, pub(0x81)));
        raw(o, tlv(0x001D, repeat(64, 0x91)));
        raw(o, tlv(0x001E, repeat(32, 0xA1)));
        raw(o, tlvU16(0x001F, 47824));
        return o.toByteArray();
    }

    static byte[] pairConfirmNoProof() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlv(0x0003, repeat(16, 0x01)));
        raw(o, tlvStr(0x0004, "客厅电视"));
        raw(o, tlvStr(0x0005, "TV-9000"));
        raw(o, tlvStr(0x0006, "1.2.3"));
        raw(o, tlvU16(0x0007, 28));
        raw(o, tlvU64(0x000A, 0x0000000000000003L));
        raw(o, tlvU8(0x000E, 1));
        return o.toByteArray();
    }

    static byte[] pairConfirmBody(byte[] proof) {
        return cat(pairConfirmNoProof(), tlv(0x000F, proof));
    }

    static byte[] pairResultNoProof() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlv(0x0003, repeat(16, 0x02)));
        raw(o, tlvStr(0x0004, "PC-ABC123"));
        raw(o, tlvStr(0x0005, "Laptop"));
        raw(o, tlvU64(0x000A, 0x000000000000000CL));
        raw(o, tlvU8(0x000B, 1));
        return o.toByteArray();
    }

    static byte[] authReqBody(byte[] proof) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlv(0x0003, repeat(16, 0x03)));
        raw(o, tlv(0x0009, repeat(16, 0x04)));
        raw(o, tlvU64(0x000A, 0x0000000000000003L));
        raw(o, tlvU16(0x0015, 50000));
        raw(o, tlv(0x000F, proof));
        return o.toByteArray();
    }

    static byte[] authOk() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU32(0x0010, 42));
        raw(o, tlvU32(0x0011, 7));
        raw(o, tlv(0x0012, repeat(16, 0x06)));
        raw(o, tlvU16(0x0013, 2000));
        raw(o, tlvU64(0x0014, 123456789L));
        raw(o, tlvU32(0x0019, 50000));
        raw(o, tlvU64(0x001A, 0x0000000000000015L));
        raw(o, tlvU16(0x001F, 47824));
        return o.toByteArray();
    }

    static byte[] authFail() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0016, 0x1003));
        raw(o, tlvStr(0x0017, "用户在 Windows 端拒绝"));
        raw(o, tlvU32(0x0018, 5000));
        return o.toByteArray();
    }

    static byte[] streamConfig() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU8(0x0020, 2));
        raw(o, tlvU16(0x0021, 1920));
        raw(o, tlvU16(0x0022, 1080));
        raw(o, tlvU8(0x0023, 60));
        raw(o, tlvU32(0x0024, 16000));
        raw(o, tlvU16(0x0025, 2000));
        raw(o, tlvU8(0x0026, 1));
        raw(o, tlvU8(0x0027, 4));
        raw(o, tlvU8(0x0028, 1));
        raw(o, tlvU8(0x0029, 1));
        raw(o, tlvU16(0x002A, 90));
        return o.toByteArray();
    }

    static byte[] streamConfigAck() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0016, 0x1008));
        raw(o, tlvStr(0x0017, "HEVC 不可用，已回退 H.264"));
        raw(o, streamConfig());
        return o.toByteArray();
    }

    static byte[] streamStart() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU32(0x0011, 99));
        raw(o, streamConfig());
        return o.toByteArray();
    }

    static byte[] ping() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU64(0x0072, 1111));
        return o.toByteArray();
    }

    static byte[] pong() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU64(0x0072, 1111));
        raw(o, tlvU64(0x0073, 2222));
        raw(o, tlvU64(0x0074, 3333));
        return o.toByteArray();
    }

    static byte[] inputEvent() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU8(0x0040, 4));
        raw(o, tlvU8(0x0041, 1));
        raw(o, tlvU16(0x0042, 0));
        raw(o, tlvU16(0x0043, 0));
        raw(o, tlvU16(0x0044, 0));
        raw(o, tlvU16(0x0045, 0));
        raw(o, tlvU8(0x0046, 0));
        ByteArrayOutputStream wheel = new ByteArrayOutputStream();
        i16(wheel, -120);
        raw(o, tlv(0x0047, wheel.toByteArray()));
        raw(o, tlvU8(0x0048, 3));
        raw(o, tlvStr(0x0049, "你好 LanScreen"));
        raw(o, tlvU32(0x004A, 123456));
        raw(o, tlvU32(0x004B, 9001));
        return o.toByteArray();
    }

    static byte[] layoutUpdate() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvStr(0x0050, "tv-1"));
        raw(o, tlvI32(0x0051, -100));
        raw(o, tlvI32(0x0052, 32));
        raw(o, tlvU32(0x0053, 1920));
        raw(o, tlvU32(0x0054, 1080));
        raw(o, tlvU8(0x0055, 2));
        raw(o, tlvU32(0x0056, 3));
        ByteArrayOutputStream rect = new ByteArrayOutputStream();
        i32(rect, 10);
        i32(rect, 20);
        i32(rect, 800);
        i32(rect, 600);
        raw(o, tlv(0x0057, rect.toByteArray()));
        raw(o, tlvU8(0x0058, 3));
        raw(o, tlvU8(0x0059, 1));
        return o.toByteArray();
    }

    static byte[] nack() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU32(0x0030, 1234));
        raw(o, tlv(0x0031, new byte[]{0x05, (byte) 0x80}));
        raw(o, tlvU8(0x0032, 2));
        return o.toByteArray();
    }

    static byte[] statsReport() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0060, 500));
        raw(o, tlvU32(0x0061, 10000));
        raw(o, tlvU32(0x0062, 42));
        raw(o, tlvU32(0x0063, 30));
        raw(o, tlvU16(0x0064, 7));
        raw(o, tlvU16(0x0065, 21));
        raw(o, tlvU16(0x0066, 60));
        raw(o, tlvU16(0x0067, 12));
        raw(o, tlvU16(0x0068, 3));
        raw(o, tlvU16(0x0069, 33));
        raw(o, tlvU32(0x006A, 16000));
        raw(o, tlvU16(0x006B, 6));
        raw(o, tlvU16(0x006C, 1));
        return o.toByteArray();
    }

    static byte[] resumeReq() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlv(0x0009, repeat(16, 0x88)));
        raw(o, tlv(0x0012, repeat(16, 0x77)));
        return o.toByteArray();
    }

    static byte[] resumeOk() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlv(0x0009, repeat(16, 0x99)));
        raw(o, tlvU32(0x0010, 5));
        raw(o, tlvU32(0x0011, 6));
        raw(o, tlvU8(0x001B, 1));
        raw(o, tlvU16(0x001F, 47824));
        raw(o, streamConfig());
        return o.toByteArray();
    }

    static byte[] disconnect() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0016, 0x100D));
        raw(o, tlvStr(0x0017, "PC 指纹不匹配"));
        raw(o, tlvU8(0x0032, 3));
        return o.toByteArray();
    }

    static byte[] errorMessage() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        raw(o, tlvU16(0x0016, 0x1002));
        raw(o, tlvStr(0x0017, "TLV 长度非法"));
        return o.toByteArray();
    }

    static byte[] pub(int seed) {
        byte[] key = repeat(65, seed);
        key[0] = 0x04;
        return key;
    }

    // ---------- 媒体 ----------

    static byte[] mediaHeader(int flags, long sessionTag, long packetSeq, long frameId,
                              int fragIndex, int fragCount, long sendTsUs) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, 0x5653);
        u8(o, 1);
        u8(o, flags);
        u32(o, sessionTag);
        u32(o, packetSeq);
        u32(o, frameId);
        u16(o, fragIndex);
        u16(o, fragCount);
        u32(o, sendTsUs);
        return o.toByteArray();
    }

    // ---------- 反馈 ----------

    static byte[] feedback(int type, long sessionTag, long feedbackSeq, long frameId,
                           byte[] bitmap, int reason) throws Exception {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, 0x4C46);
        u8(o, 1);
        u8(o, type);
        u32(o, sessionTag);
        u32(o, feedbackSeq);
        u32(o, frameId);
        u16(o, bitmap.length);
        u16(o, reason);
        raw(o, bitmap);
        byte[] mac = hmac(TEST_KEY, o.toByteArray());
        o.write(mac, 0, 8);
        return o.toByteArray();
    }

    // ---------- 发现 ----------

    static byte[] discovery(int type, long requestId, byte[] body) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u32(o, 0x4C534431L);
        u8(o, 1);
        u8(o, type);
        u16(o, body.length);
        u32(o, requestId);
        raw(o, body);
        return o.toByteArray();
    }

    static byte[] dnsName(String name) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (String label : name.split("\\.")) {
            if (label.isEmpty()) continue;
            byte[] bytes = label.getBytes(StandardCharsets.US_ASCII);
            u8(o, bytes.length);
            raw(o, bytes);
        }
        u8(o, 0);
        return o.toByteArray();
    }

    static byte[] txtRdata(List<String> items) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        for (String item : items) {
            byte[] bytes = item.getBytes(StandardCharsets.UTF_8);
            u8(o, bytes.length);
            raw(o, bytes);
        }
        return o.toByteArray();
    }

    // ---------- JSON 输出 ----------

    static String jsonEscape(String s) {
        StringBuilder sb = new StringBuilder();
        for (char c : s.toCharArray()) {
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) sb.append(String.format("\\u%04x", (int) c));
                    else sb.append(c);
            }
        }
        return sb.toString();
    }

    static void write(Path path, String content) throws IOException {
        Files.createDirectories(path.getParent());
        Files.write(path, content.getBytes(StandardCharsets.UTF_8));
        System.out.println("wrote " + path + " (" + content.getBytes(StandardCharsets.UTF_8).length + " B)");
    }

    // ---------- 主流程 ----------

    public static void main(String[] args) throws Exception {
        if (args.length < 1) {
            System.err.println("用法: GenVectors <输出目录>");
            System.exit(2);
        }
        final Path outDir = Paths.get(args[0]);

        // 自检：RFC 5869 Test Case 1
        byte[] selfKdf = hkdf(repeat(22, 0x0b), hex("000102030405060708090a0b0c"),
                hex("f0f1f2f3f4f5f6f7f8f9"), 42);
        String selfHex = hex(selfKdf);
        String rfc = "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865";
        if (!selfHex.equals(rfc)) {
            throw new IllegalStateException("HKDF 自检失败: " + selfHex);
        }

        // ---------- crypto_hkdf.json ----------
        StringBuilder kdf = new StringBuilder();
        kdf.append("{\n  \"spec_version\": 1,\n");
        kdf.append("  \"source\": \"RFC 5869 Appendix A (SHA-256 Test Cases 1-3)\",\n");
        kdf.append("  \"cases\": [\n");
        kdf.append("    {\"name\": \"rfc5869_tc1\", \"ikm\": \"").append(hex(repeat(22, 0x0b)))
                .append("\", \"salt\": \"000102030405060708090a0b0c\", \"info\": \"f0f1f2f3f4f5f6f7f8f9\", \"length\": 42, \"okm\": \"")
                .append(hex(hkdf(repeat(22, 0x0b), hex("000102030405060708090a0b0c"), hex("f0f1f2f3f4f5f6f7f8f9"), 42)))
                .append("\"},\n");
        byte[] ikm2 = new byte[80];
        byte[] salt2 = new byte[80];
        byte[] info2 = new byte[80];
        for (int i = 0; i < 80; i++) {
            ikm2[i] = (byte) i;
            salt2[i] = (byte) (0x60 + i);
            info2[i] = (byte) (0xB0 + i);
        }
        kdf.append("    {\"name\": \"rfc5869_tc2\", \"ikm\": \"").append(hex(ikm2))
                .append("\", \"salt\": \"").append(hex(salt2)).append("\", \"info\": \"")
                .append(hex(info2)).append("\", \"length\": 82, \"okm\": \"")
                .append(hex(hkdf(ikm2, salt2, info2, 82))).append("\"},\n");
        kdf.append("    {\"name\": \"rfc5869_tc3\", \"ikm\": \"").append(hex(repeat(22, 0x0b)))
                .append("\", \"salt\": \"\", \"info\": \"\", \"length\": 42, \"okm\": \"")
                .append(hex(hkdf(repeat(22, 0x0b), new byte[0], new byte[0], 42))).append("\"}\n");
        kdf.append("  ]\n}\n");
        write(outDir.resolve("crypto_hkdf.json"), kdf.toString());

        // ---------- handshake.json ----------
        KeyPairGenerator kpg = KeyPairGenerator.getInstance("EC");
        kpg.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair serverEph = kpg.generateKeyPair();
        KeyPair deviceEph = kpg.generateKeyPair();

        KeyAgreement ka = KeyAgreement.getInstance("ECDH");
        ka.init(serverEph.getPrivate());
        ka.doPhase(deviceEph.getPublic(), true);
        byte[] shared = ka.generateSecret();

        byte[] serverEphPub = encodeEcPoint(((java.security.interfaces.ECPublicKey) serverEph.getPublic()).getW());
        byte[] deviceEphPub = encodeEcPoint(((java.security.interfaces.ECPublicKey) deviceEph.getPublic()).getW());
        byte[] serverEphPriv = fixed32(((java.security.interfaces.ECPrivateKey) serverEph.getPrivate()).getS());
        byte[] deviceEphPriv = fixed32(((java.security.interfaces.ECPrivateKey) deviceEph.getPrivate()).getS());

        byte[] serverId = repeat(16, 0x10);
        byte[] deviceId = repeat(16, 0x20);
        byte[] serverIdentity = pub(0x30);
        byte[] deviceIdentity = pub(0x40);
        byte[] serverNonce = repeat(16, 0x70);
        byte[] deviceNonce = repeat(16, 0x80);

        byte[] transcriptInput = cat("LanScreen/1".getBytes(StandardCharsets.US_ASCII),
                leU16(1), serverId, deviceId, serverIdentity, deviceIdentity,
                serverEphPub, deviceEphPub, serverNonce, deviceNonce, new byte[]{1});
        byte[] transcript = sha256(transcriptInput);
        String code = String.format("%06d", (((transcript[0] & 0xFFL) << 24) |
                ((transcript[1] & 0xFFL) << 16) | ((transcript[2] & 0xFFL) << 8) |
                (transcript[3] & 0xFFL)) % 1000000L);

        byte[] pairingSecret = hkdf(shared, transcript, "LanScreen-PSK-v1".getBytes(StandardCharsets.US_ASCII), 32);
        byte[] storedPsk = repeat(32, 0x5A);
        byte[] combined = hkdf(cat(storedPsk, pairingSecret), transcript,
                "LanScreen-PSK-Combine-v1".getBytes(StandardCharsets.US_ASCII), 32);

        byte[] pairMaterial = hkdf(combined, transcript, "LanScreen-Pair-v1".getBytes(StandardCharsets.US_ASCII), 72);
        byte[] sessionMaterial = hkdf(combined, cat(deviceNonce, serverNonce),
                "LanScreen-Session-v1".getBytes(StandardCharsets.US_ASCII), 144);

        byte[] pairBody = pairConfirmNoProof();
        byte[] proofC = hmac(combined, cat("LSPAIR1/client".getBytes(StandardCharsets.US_ASCII),
                transcript, new byte[]{0x03}, leU16(pairBody.length), pairBody));
        byte[] resultBody = pairResultNoProof();
        byte[] proofS = hmac(combined, cat("LSPAIR1/server".getBytes(StandardCharsets.US_ASCII),
                transcript, new byte[]{0x04}, leU16(resultBody.length), resultBody));
        // AUTH_REQ 的 nonceC2 是客户端新生成的随机数，与 HELLO 的 device_nonce 不同，
        // 因此单独给出，避免测试端误用 device_nonce 计算 proofAuth。
        byte[] authNonceC2 = repeat(16, 0x04);
        byte[] proofAuth = hmac(combined, cat("LSAUTH1".getBytes(StandardCharsets.US_ASCII),
                repeat(16, 0x20), authNonceC2, serverNonce));

        StringBuilder hs = new StringBuilder();
        hs.append("{\n  \"spec_version\": 1,\n");
        hs.append("  \"note\": \"由 tools/GenVectors.java 生成；ECDH 为真实 P-256 派生，私有标量一并给出以便双端复核大端约定\",\n");
        hs.append("  \"inputs\": {\n");
        hs.append("    \"proto\": 1,\n");
        hs.append("    \"server_id\": \"").append(hex(serverId)).append("\",\n");
        hs.append("    \"device_id\": \"").append(hex(deviceId)).append("\",\n");
        hs.append("    \"server_identity_pub\": \"").append(hex(serverIdentity)).append("\",\n");
        hs.append("    \"device_identity_pub\": \"").append(hex(deviceIdentity)).append("\",\n");
        hs.append("    \"server_eph_pub\": \"").append(hex(serverEphPub)).append("\",\n");
        hs.append("    \"device_eph_pub\": \"").append(hex(deviceEphPub)).append("\",\n");
        hs.append("    \"server_eph_private\": \"").append(hex(serverEphPriv)).append("\",\n");
        hs.append("    \"device_eph_private\": \"").append(hex(deviceEphPriv)).append("\",\n");
        hs.append("    \"server_nonce\": \"").append(hex(serverNonce)).append("\",\n");
        hs.append("    \"device_nonce\": \"").append(hex(deviceNonce)).append("\",\n");
        hs.append("    \"auth_nonce_c2\": \"").append(hex(authNonceC2)).append("\",\n");
        hs.append("    \"pairing_policy\": 1\n  },\n");
        hs.append("  \"shared_secret\": \"").append(hex(shared)).append("\",\n");
        hs.append("  \"stored_psk\": \"").append(hex(storedPsk)).append("\",\n");
        hs.append("  \"expected\": {\n");
        hs.append("    \"transcript\": \"").append(hex(transcript)).append("\",\n");
        hs.append("    \"code\": \"").append(code).append("\",\n");
        hs.append("    \"pairing_secret\": \"").append(hex(pairingSecret)).append("\",\n");
        hs.append("    \"combined_psk\": \"").append(hex(combined)).append("\",\n");
        hs.append("    \"pair_key_c2s\": \"").append(hex(Arrays.copyOfRange(pairMaterial, 0, 32))).append("\",\n");
        hs.append("    \"pair_key_s2c\": \"").append(hex(Arrays.copyOfRange(pairMaterial, 32, 64))).append("\",\n");
        hs.append("    \"pair_salt_c2s\": \"").append(hex(Arrays.copyOfRange(pairMaterial, 64, 68))).append("\",\n");
        hs.append("    \"pair_salt_s2c\": \"").append(hex(Arrays.copyOfRange(pairMaterial, 68, 72))).append("\",\n");
        hs.append("    \"session_ctrl_key_c2s\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 0, 32))).append("\",\n");
        hs.append("    \"session_ctrl_key_s2c\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 32, 64))).append("\",\n");
        hs.append("    \"session_video_key\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 64, 96))).append("\",\n");
        hs.append("    \"session_audio_key\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 96, 128))).append("\",\n");
        hs.append("    \"session_ctrl_salt_c2s\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 128, 132))).append("\",\n");
        hs.append("    \"session_ctrl_salt_s2c\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 132, 136))).append("\",\n");
        hs.append("    \"session_video_salt\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 136, 140))).append("\",\n");
        hs.append("    \"session_audio_salt\": \"").append(hex(Arrays.copyOfRange(sessionMaterial, 140, 144))).append("\",\n");
        hs.append("    \"pair_confirm_body_no_proof\": \"").append(hex(pairBody)).append("\",\n");
        hs.append("    \"pair_result_body_no_proof\": \"").append(hex(resultBody)).append("\",\n");
        hs.append("    \"proof_c\": \"").append(hex(proofC)).append("\",\n");
        hs.append("    \"proof_s\": \"").append(hex(proofS)).append("\",\n");
        hs.append("    \"proof_auth\": \"").append(hex(proofAuth)).append("\"\n");
        hs.append("  }\n}\n");
        write(outDir.resolve("handshake.json"), hs.toString());

        // ---------- ecdsa.json ----------
        KeyPair signer = kpg.generateKeyPair();
        byte[] message = "LanScreen/1 ecdsa test vector".getBytes(StandardCharsets.UTF_8);
        Signature signer2 = Signature.getInstance("SHA256withECDSA");
        signer2.initSign(signer.getPrivate());
        signer2.update(message);
        byte[] der = signer2.sign();
        byte[] rawSig = derToRaw(der);
        byte[] signerPub = encodeEcPoint(((java.security.interfaces.ECPublicKey) signer.getPublic()).getW());
        // 自检：Java 自己先验一遍
        Signature verifier = Signature.getInstance("SHA256withECDSA");
        verifier.initVerify(signer.getPublic());
        verifier.update(message);
        if (!verifier.verify(rawToDer(rawSig))) throw new IllegalStateException("ECDSA 自检失败");

        StringBuilder ec = new StringBuilder();
        ec.append("{\n  \"spec_version\": 1,\n");
        ec.append("  \"note\": \"JCA 生成并自检的 P-256 签名；C++/Kotlin 必须验签通过，篡改后必须失败\",\n");
        ec.append("  \"public_key\": \"").append(hex(signerPub)).append("\",\n");
        ec.append("  \"message_utf8\": \"LanScreen/1 ecdsa test vector\",\n");
        ec.append("  \"signature_r_s\": \"").append(hex(rawSig)).append("\",\n");
        ec.append("  \"fingerprint\": \"").append(hex(sha256(signerPub))).append("\"\n}\n");
        write(outDir.resolve("ecdsa.json"), ec.toString());

        // ---------- control_frames.json ----------
        record Frame(String name, int type, boolean encrypted, long seq, byte[] body) {}
        List<Frame> frames = new ArrayList<>();
        frames.add(new Frame("hello", 0x01, false, 0, hello()));
        frames.add(new Frame("hello_ack", 0x02, false, 0, helloAck()));
        frames.add(new Frame("auth_fail_plaintext", 0x07, false, 0, authFail()));
        frames.add(new Frame("pair_confirm", 0x03, true, 1, pairConfirmBody(proofC)));
        frames.add(new Frame("pair_result", 0x04, true, 1, pairResultNoProofWithProof(proofS)));
        frames.add(new Frame("auth_req", 0x05, true, 2, authReqBody(proofAuth)));
        frames.add(new Frame("auth_ok", 0x06, true, 1, authOk()));
        frames.add(new Frame("stream_config", 0x10, true, 1, streamConfig()));
        frames.add(new Frame("stream_config_ack", 0x11, true, 1, streamConfigAck()));
        frames.add(new Frame("stream_start", 0x12, true, 1, streamStart()));
        frames.add(new Frame("ping", 0x20, true, 1, ping()));
        frames.add(new Frame("pong", 0x21, true, 1, pong()));
        frames.add(new Frame("input_event", 0x18, true, 1, inputEvent()));
        frames.add(new Frame("layout_update", 0x1B, true, 1, layoutUpdate()));
        frames.add(new Frame("nack", 0x15, true, 1, nack()));
        frames.add(new Frame("stats_report", 0x16, true, 1, statsReport()));
        frames.add(new Frame("resume_req", 0x22, true, 1, resumeReq()));
        frames.add(new Frame("resume_ok", 0x23, true, 1, resumeOk()));
        frames.add(new Frame("disconnect", 0x24, true, 1, disconnect()));
        frames.add(new Frame("error", 0x7F, true, 1, errorMessage()));

        StringBuilder cf = new StringBuilder();
        cf.append("{\n  \"spec_version\": 1,\n");
        cf.append("  \"key\": \"").append(hex(TEST_KEY)).append("\",\n");
        cf.append("  \"salt\": \"").append(hex(TEST_SALT)).append("\",\n");
        cf.append("  \"frames\": [\n");
        for (int i = 0; i < frames.size(); i++) {
            Frame f = frames.get(i);
            byte[] frameBytes = f.encrypted ? sealAt(f.type, f.body, f.seq) : controlPlain(f.type, f.body);
            cf.append("    {\"name\": \"").append(f.name).append("\", \"type\": ").append(f.type)
                    .append(", \"encrypted\": ").append(f.encrypted)
                    .append(", \"seq\": ").append(f.seq)
                    .append(", \"hex\": \"").append(hex(frameBytes))
                    .append("\", \"plaintext_hex\": \"").append(hex(f.body)).append("\"}");
            cf.append(i + 1 == frames.size() ? "\n" : ",\n");
        }
        cf.append("  ]\n}\n");
        write(outDir.resolve("control_frames.json"), cf.toString());

        // ---------- media_packets.json ----------
        byte[] mediaFrame = new byte[2500];
        for (int i = 0; i < mediaFrame.length; i++) mediaFrame[i] = (byte) (i * 7 + 3);
        int fragCount = (mediaFrame.length + 1159) / 1160;
        StringBuilder mp = new StringBuilder();
        mp.append("{\n  \"spec_version\": 1,\n");
        mp.append("  \"fragment_cases\": [\n    {\n");
        mp.append("      \"name\": \"fragment_2500_h264_keyframe\",\n");
        mp.append("      \"session_tag\": 7, \"first_seq\": 100, \"frame_id\": 55,\n");
        mp.append("      \"payload_type\": 1, \"extra_flags\": 1, \"send_ts_us\": 123456,\n");
        mp.append("      \"frame_hex\": \"").append(hex(mediaFrame)).append("\",\n");
        mp.append("      \"fragments\": [\n");
        for (int i = 0; i < fragCount; i++) {
            int offset = i * 1160;
            int length = Math.min(1160, mediaFrame.length - offset);
            byte[] payload = Arrays.copyOfRange(mediaFrame, offset, offset + length);
            mp.append("        {\"packet_seq\": ").append(100 + i)
                    .append(", \"frag_index\": ").append(i)
                    .append(", \"frag_count\": ").append(fragCount)
                    .append(", \"marker\": ").append(i + 1 == fragCount)
                    .append(", \"payload_hex\": \"").append(hex(payload)).append("\"}");
            mp.append(i + 1 == fragCount ? "\n" : ",\n");
        }
        mp.append("      ]\n    }\n  ],\n");

        // 加密媒体包：单分片、KEYFRAME、视频密钥
        byte[] videoKey = repeat(32, 0x51);
        byte[] videoSalt = new byte[]{0x61, 0x62, 0x63, 0x64};
        byte[] mediaPlain = new byte[300];
        for (int i = 0; i < mediaPlain.length; i++) mediaPlain[i] = (byte) (0xA0 + (i % 16));
        long packetSeq = 1;
        int flags = 0x01 | (1 << 5);  // KEYFRAME | payloadType=1
        byte[] mh = mediaHeader(flags, 77, packetSeq, 10, 0, 1, 1000);
        byte[] nh = mediaHeader(flags | 0x10, 77, packetSeq, 10, 0, 1, 1000);
        byte[] nonce = cat(videoSalt, leU64(packetSeq));
        byte[] sealedMedia = aesGcmEncrypt(videoKey, nonce, nh, mediaPlain);
        byte[] datagram = cat(nh, sealedMedia);

        mp.append("  \"sealed_cases\": [\n    {\n");
        mp.append("      \"name\": \"sealed_h264_keyframe\",\n");
        mp.append("      \"key\": \"").append(hex(videoKey)).append("\",\n");
        mp.append("      \"salt\": \"").append(hex(videoSalt)).append("\",\n");
        mp.append("      \"session_tag\": 77, \"packet_seq\": 1, \"frame_id\": 10,\n");
        mp.append("      \"flags\": ").append(flags).append(", \"frag_index\": 0, \"frag_count\": 1, \"send_ts_us\": 1000,\n");
        mp.append("      \"plaintext_hex\": \"").append(hex(mediaPlain)).append("\",\n");
        mp.append("      \"datagram_hex\": \"").append(hex(datagram)).append("\"\n");
        mp.append("    }\n  ]\n}\n");
        write(outDir.resolve("media_packets.json"), mp.toString());

        // ---------- feedback_packets.json ----------
        StringBuilder fb = new StringBuilder();
        fb.append("{\n  \"spec_version\": 1,\n");
        fb.append("  \"key\": \"").append(hex(TEST_KEY)).append("\",\n");
        fb.append("  \"cases\": [\n");
        fb.append("    {\"name\": \"nack\", \"type\": 1, \"session_tag\": 287454020, \"feedback_seq\": 9, \"frame_id\": 777, \"reason\": 0, \"bitmap_hex\": \"0508\", \"datagram_hex\": \"")
                .append(hex(feedback(1, 287454020L, 9, 777, new byte[]{0x05, 0x08}, 0))).append("\"},\n");
        fb.append("    {\"name\": \"keyframe_req\", \"type\": 2, \"session_tag\": 5, \"feedback_seq\": 1, \"frame_id\": 42, \"reason\": 2, \"bitmap_hex\": \"\", \"datagram_hex\": \"")
                .append(hex(feedback(2, 5, 1, 42, new byte[0], 2))).append("\"}\n");
        fb.append("  ]\n}\n");
        write(outDir.resolve("feedback_packets.json"), fb.toString());

        // ---------- discovery.json ----------
        byte[] serverId2 = repeat(16, 0x12);
        byte[] fingerprint = repeat(32, 0x34);
        StringBuilder disc = new StringBuilder();
        disc.append("{\n  \"spec_version\": 1,\n  \"udp_cases\": [\n");

        ByteArrayOutputStream probeBody = new ByteArrayOutputStream();
        raw(probeBody, tlvU16(0x0001, 1));
        raw(probeBody, tlvU16(0x0002, 1));
        byte[] probe = discovery(1, 1234, probeBody.toByteArray());
        disc.append("    {\"name\": \"probe\", \"type\": 1, \"datagram_hex\": \"").append(hex(probe))
                .append("\", \"request_id\": 1234, \"server_id_hex\": \"\", \"alias\": \"\", \"tcp_port\": 47821, \"fingerprint_hex\": \"\", \"consent\": false},\n");

        ByteArrayOutputStream announceBody = new ByteArrayOutputStream();
        raw(announceBody, tlvU16(0x0001, 1));
        raw(announceBody, tlvU16(0x0002, 1));
        raw(announceBody, tlv(0x0003, serverId2));
        raw(announceBody, tlvStr(0x0004, "PC-ABC123"));
        raw(announceBody, tlvU16(0x0015, 47821));
        raw(announceBody, tlv(0x001E, fingerprint));
        raw(announceBody, tlvU8(0x000C, 1));
        byte[] announce = discovery(2, 0xDEADBEEFL, announceBody.toByteArray());
        disc.append("    {\"name\": \"announce\", \"type\": 2, \"datagram_hex\": \"").append(hex(announce))
                .append("\", \"request_id\": 3735928559, \"server_id_hex\": \"").append(hex(serverId2))
                .append("\", \"alias\": \"PC-ABC123\", \"tcp_port\": 47821, \"fingerprint_hex\": \"")
                .append(hex(fingerprint)).append("\", \"consent\": true},\n");

        ByteArrayOutputStream byeBody = new ByteArrayOutputStream();
        raw(byeBody, tlvU16(0x0001, 1));
        raw(byeBody, tlvU16(0x0002, 1));
        raw(byeBody, tlv(0x0003, repeat(16, 0x55)));
        byte[] bye = discovery(3, 7, byeBody.toByteArray());
        disc.append("    {\"name\": \"bye\", \"type\": 3, \"datagram_hex\": \"").append(hex(bye))
                .append("\", \"request_id\": 7, \"server_id_hex\": \"").append(hex(repeat(16, 0x55)))
                .append("\", \"alias\": \"\", \"tcp_port\": 47821, \"fingerprint_hex\": \"\", \"consent\": false}\n");
        disc.append("  ],\n  \"txt_cases\": [\n");

        ByteArrayOutputStream txtInfo = new ByteArrayOutputStream();
        List<String> txtItems = List.of("v=1", "id=" + hex(serverId2), "alias=PC-ABC123",
                "fp=" + hex(fingerprint), "port=47821", "consent=1");
        disc.append("    {\"name\": \"announce_txt\", \"service_info\": {");
        disc.append("\"server_id\": \"").append(hex(serverId2)).append("\", ");
        disc.append("\"alias\": \"PC-ABC123\", ");
        disc.append("\"fingerprint\": \"").append(hex(fingerprint)).append("\", ");
        disc.append("\"port\": 47821, \"consent\": true, \"version\": 1}, ");
        disc.append("\"instance_label\": \"LanScreen-").append(hex(Arrays.copyOfRange(serverId2, 0, 8))).append("\", ");
        disc.append("\"txt_hex\": \"").append(hex(txtRdata(txtItems))).append("\"}\n");
        disc.append("  ],\n  \"dns_name_cases\": [\n");
        disc.append("    {\"name\": \"service_type\", \"text\": \"_lanscreen._tcp.local.\", \"hex\": \"")
                .append(hex(dnsName("_lanscreen._tcp.local."))).append("\"},\n");
        disc.append("    {\"name\": \"instance\", \"text\": \"LanScreen-1200000000000000._lanscreen._tcp.local.\", \"hex\": \"")
                .append(hex(dnsName("LanScreen-1200000000000000._lanscreen._tcp.local."))).append("\"}\n");
        disc.append("  ]\n}\n");
        write(outDir.resolve("discovery.json"), disc.toString());

        System.out.println("完成：全部向量已生成并通过 HKDF/ECDSA 自检");
    }

    static byte[] pairResultNoProofWithProof(byte[] proof) {
        return cat(pairResultNoProof(), tlv(0x000F, proof));
    }

    static byte[] sealAt(int type, byte[] body, long seq) throws Exception {
        // 生成器直接按目标 seq 加密（等价于客户端先发送了 seq-1 条消息）
        return controlSealed(type, body, seq);
    }

    static byte[] leU16(int v) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        u16(o, v);
        return o.toByteArray();
    }

    static byte[] fixed32(BigInteger value) {
        byte[] out = new byte[32];
        byte[] src = value.toByteArray();
        int copy = Math.min(src.length, 32);
        System.arraycopy(src, src.length - copy, out, 32 - copy, copy);
        return out;
    }

    static byte[] encodeEcPoint(ECPoint point) {
        byte[] out = new byte[65];
        out[0] = 0x04;
        byte[] x = fixed32(point.getAffineX());
        byte[] y = fixed32(point.getAffineY());
        System.arraycopy(x, 0, out, 1, 32);
        System.arraycopy(y, 0, out, 33, 32);
        return out;
    }

    // DER (SEQUENCE of INTEGER r,s) → 64B r||s
    static byte[] derToRaw(byte[] der) {
        int offset = 2;
        if ((der[1] & 0x80) != 0) offset = 2 + (der[1] & 0x7F);
        if (der[offset] != 0x02) throw new IllegalArgumentException("DER 缺少 r");
        int rLen = der[offset + 1];
        byte[] r = Arrays.copyOfRange(der, offset + 2, offset + 2 + rLen);
        offset = offset + 2 + rLen;
        if (der[offset] != 0x02) throw new IllegalArgumentException("DER 缺少 s");
        int sLen = der[offset + 1];
        byte[] s = Arrays.copyOfRange(der, offset + 2, offset + 2 + sLen);
        byte[] out = new byte[64];
        System.arraycopy(trimLeading(r), 0, out, 32 - trimLeading(r).length, trimLeading(r).length);
        System.arraycopy(trimLeading(s), 0, out, 64 - trimLeading(s).length, trimLeading(s).length);
        return out;
    }

    static byte[] trimLeading(byte[] value) {
        int start = 0;
        while (start < value.length - 1 && value[start] == 0) start++;
        return Arrays.copyOfRange(value, start, value.length);
    }

    // 64B r||s → DER
    static byte[] rawToDer(byte[] raw) {
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        for (int i = 0; i < 2; i++) {
            byte[] comp = Arrays.copyOfRange(raw, i * 32, (i + 1) * 32);
            BigInteger value = new BigInteger(1, comp);
            byte[] encoded = value.toByteArray();
            u8(body, 0x02);
            u8(body, encoded.length);
            raw(body, encoded);
        }
        byte[] bodyBytes = body.toByteArray();
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        u8(out, 0x30);
        u8(out, bodyBytes.length);
        raw(out, bodyBytes);
        return out.toByteArray();
    }
}
