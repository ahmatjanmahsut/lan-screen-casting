import java.math.BigInteger;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.*;
import java.security.spec.*;
import java.util.*;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/** 自检向量内部一致性：transcript/HKDF/证明/ECDSA（独立于 C++/Kotlin）。 */
public final class VerifyVectors {
    static byte[] hex(String s) {
        byte[] out = new byte[s.length() / 2];
        for (int i = 0; i < out.length; i++)
            out[i] = (byte) Integer.parseInt(s.substring(2 * i, 2 * i + 2), 16);
        return out;
    }
    static String hex(byte[] b) {
        StringBuilder sb = new StringBuilder();
        for (byte x : b) sb.append(String.format("%02x", x));
        return sb.toString();
    }
    static byte[] cat(byte[]... parts) {
        int n = 0;
        for (byte[] p : parts) n += p.length;
        byte[] out = new byte[n];
        int o = 0;
        for (byte[] p : parts) { System.arraycopy(p, 0, out, o, p.length); o += p.length; }
        return out;
    }
    static byte[] le16(int v) { return new byte[]{(byte) v, (byte) (v >> 8)}; }
    static byte[] sha256(byte[] d) throws Exception {
        return MessageDigest.getInstance("SHA-256").digest(d);
    }
    static byte[] hmac(byte[] key, byte[] data) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        return mac.doFinal(data);
    }
    static byte[] hkdf(byte[] ikm, byte[] salt, byte[] info, int len) throws Exception {
        if (salt.length == 0) salt = new byte[32];
        byte[] prk = hmac(salt, ikm);
        byte[] out = new byte[len];
        byte[] prev = new byte[0];
        int counter = 1, off = 0;
        while (off < len) {
            prev = hmac(prk, cat(prev, info, new byte[]{(byte) counter++}));
            int take = Math.min(prev.length, len - off);
            System.arraycopy(prev, 0, out, off, take);
            off += take;
        }
        return out;
    }
    // 从扁平 JSON 文本里取字符串/数字（仅本文件结构，够用）
    static String str(String text, String key) {
        String needle = "\"" + key + "\": \"";
        int i = text.indexOf(needle);
        if (i < 0) return null;
        int start = i + needle.length();
        int end = text.indexOf('"', start);
        return text.substring(start, end);
    }
    static int num(String text, String key) {
        String needle = "\"" + key + "\": ";
        int i = text.indexOf(needle);
        if (i < 0) return -1;
        int start = i + needle.length();
        int end = start;
        while (end < text.length() && (Character.isDigit(text.charAt(end)) || text.charAt(end) == '-')) end++;
        return Integer.parseInt(text.substring(start, end));
    }
    static byte[] rawToDer(byte[] raw) {
        java.io.ByteArrayOutputStream body = new java.io.ByteArrayOutputStream();
        for (int i = 0; i < 2; i++) {
            BigInteger v = new BigInteger(1, Arrays.copyOfRange(raw, i * 32, (i + 1) * 32));
            byte[] enc = v.toByteArray();
            body.write(0x02); body.write(enc.length); body.writeBytes(enc);
        }
        byte[] b = body.toByteArray();
        byte[] out = new byte[b.length + 2];
        out[0] = 0x30; out[1] = (byte) b.length;
        System.arraycopy(b, 0, out, 2, b.length);
        return out;
    }

    public static void main(String[] args) throws Exception {
        Path dir = Paths.get(args[0]);

        // ---- handshake ----
        String hs = Files.readString(dir.resolve("handshake.json"), StandardCharsets.UTF_8);
        byte[] serverId = hex(str(hs, "server_id"));
        byte[] deviceId = hex(str(hs, "device_id"));
        byte[] sidPub = hex(str(hs, "server_identity_pub"));
        byte[] didPub = hex(str(hs, "device_identity_pub"));
        byte[] sEph = hex(str(hs, "server_eph_pub"));
        byte[] dEph = hex(str(hs, "device_eph_pub"));
        byte[] sNonce = hex(str(hs, "server_nonce"));
        byte[] dNonce = hex(str(hs, "device_nonce"));
        byte[] preimage = cat("LanScreen/1".getBytes(StandardCharsets.US_ASCII), le16(1),
                serverId, deviceId, sidPub, didPub, sEph, dEph, sNonce, dNonce, new byte[]{1});
        byte[] transcript = sha256(preimage);
        System.out.println("preimage_len=" + preimage.length);
        System.out.println("recomputed_transcript=" + hex(transcript));
        System.out.println("vector_transcript   =" + str(hs, "transcript"));
        System.out.println("transcript_match=" + hex(transcript).equals(str(hs, "transcript")));

        byte[] shared = hex(str(hs, "shared_secret"));
        byte[] stored = hex(str(hs, "stored_psk"));
        byte[] pairSecret = hex(str(hs, "pairing_secret"));
        byte[] combined = hex(str(hs, "combined_psk"));
        System.out.println("pairing_secret_match=" + hex(hkdf(shared, transcript,
                "LanScreen-PSK-v1".getBytes(StandardCharsets.US_ASCII), 32)).equals(hex(pairSecret)));
        System.out.println("combined_match=" + hex(hkdf(cat(stored, pairSecret), transcript,
                "LanScreen-PSK-Combine-v1".getBytes(StandardCharsets.US_ASCII), 32)).equals(hex(combined)));

        byte[] pairBody = hex(str(hs, "pair_confirm_body_no_proof"));
        byte[] proofC = hmac(combined, cat("LSPAIR1/client".getBytes(StandardCharsets.US_ASCII),
                transcript, new byte[]{0x03}, le16(pairBody.length), pairBody));
        System.out.println("proof_c_match=" + hex(proofC).equals(str(hs, "proof_c")));

        byte[] resultBody = hex(str(hs, "pair_result_body_no_proof"));
        byte[] proofS = hmac(combined, cat("LSPAIR1/server".getBytes(StandardCharsets.US_ASCII),
                transcript, new byte[]{0x04}, le16(resultBody.length), resultBody));
        System.out.println("proof_s_match=" + hex(proofS).equals(str(hs, "proof_s")));

        byte[] authNonce = hex(str(hs, "auth_nonce_c2"));
        byte[] nonceS = hex(str(hs, "server_nonce"));
        byte[] proofAuth = hmac(combined, cat("LSAUTH1".getBytes(StandardCharsets.US_ASCII),
                deviceId, authNonce, nonceS));
        System.out.println("proof_auth_match=" + hex(proofAuth).equals(str(hs, "proof_auth")));

        byte[] session = hkdf(combined, cat(hex(str(hs, "device_nonce")), nonceS),
                "LanScreen-Session-v1".getBytes(StandardCharsets.US_ASCII), 144);
        byte[] ctrlKeyC2S = Arrays.copyOfRange(session, 0, 32);
        System.out.println("session_key_match=" + hex(ctrlKeyC2S).equals(str(hs, "session_ctrl_key_c2s")));

        // ---- ecdsa ----
        String ec = Files.readString(dir.resolve("ecdsa.json"), StandardCharsets.UTF_8);
        byte[] pub = hex(str(ec, "public_key"));
        byte[] sig = hex(str(ec, "signature_r_s"));
        byte[] message = "LanScreen/1 ecdsa test vector".getBytes(StandardCharsets.UTF_8);
        AlgorithmParameters ap = AlgorithmParameters.getInstance("EC");
        ap.init(new ECGenParameterSpec("secp256r1"));
        ECParameterSpec spec = ap.getParameterSpec(ECParameterSpec.class);
        PublicKey key = KeyFactory.getInstance("EC").generatePublic(new ECPublicKeySpec(
                new ECPoint(new BigInteger(1, Arrays.copyOfRange(pub, 1, 33)),
                        new BigInteger(1, Arrays.copyOfRange(pub, 33, 65))), spec));
        Signature verifier = Signature.getInstance("SHA256withECDSA");
        verifier.initVerify(key);
        verifier.update(message);
        System.out.println("raw_sig_len=" + sig.length);
        System.out.println("java_verify_vector=" + verifier.verify(rawToDer(sig)));
    }
}
