package com.lanscreen.tv.control

import com.lanscreen.tv.proto.Codec
import com.lanscreen.tv.proto.ControlCodec
import com.lanscreen.tv.proto.ControlFrame
import com.lanscreen.tv.proto.Crypto
import com.lanscreen.tv.proto.DeviceInfo
import com.lanscreen.tv.proto.DiscoveryCodec
import com.lanscreen.tv.proto.EcKeys
import com.lanscreen.tv.proto.HandshakeState
import com.lanscreen.tv.proto.LayoutRect
import com.lanscreen.tv.proto.Protocol
import com.lanscreen.tv.proto.ProtocolException
import com.lanscreen.tv.proto.RateControl
import com.lanscreen.tv.proto.ScaleMode
import com.lanscreen.tv.proto.StreamConfig
import com.lanscreen.tv.proto.Tlv
import java.io.ByteArrayOutputStream
import java.io.DataInputStream
import java.io.DataOutputStream
import java.net.InetSocketAddress
import java.net.Socket

/**
 * 控制通道（TCP 47821）：连接 + 16B 头读写。
 * 加密在会话密钥派生后启用（MsgIo 与 SessionKeys 配合）。
 */
class ControlConnection {

    var socket: Socket? = null; private set
    private var input: DataInputStream? = null
    private var output: DataOutputStream? = null

    /** TCP 连接（3s 超时） */
    fun connect(host: String, port: Int, timeoutMs: Int = 3000) {
        val s = Socket()
        s.tcpNoDelay = true
        s.connect(InetSocketAddress(host, port), timeoutMs)
        socket = s
        input = DataInputStream(s.getInputStream().buffered())
        output = DataOutputStream(s.getOutputStream().buffered())
    }

    /** 阻塞读一帧（头 + body），超时由 soTimeout 控制 */
    fun readFrame(): ControlFrame {
        val ins = input ?: throw ProtocolException("连接未建立")
        val head = ByteArray(Protocol.CTRL_HEADER_LEN)
        ins.readFully(head)
        // 解析 bodyLen
        val bodyLen = ((head[4].toInt() and 0xFF) or
                ((head[5].toInt() and 0xFF) shl 8) or
                ((head[6].toInt() and 0xFF) shl 16) or
                ((head[7].toInt() and 0xFF) shl 24))
        if (bodyLen < 0 || bodyLen > Protocol.MAX_CTRL_BODY) throw ProtocolException("body 越界: $bodyLen")
        val body = if (bodyLen > 0) ByteArray(bodyLen).also { ins.readFully(it) } else ByteArray(0)
        val full = ByteArray(Protocol.CTRL_HEADER_LEN + bodyLen)
        System.arraycopy(head, 0, full, 0, Protocol.CTRL_HEADER_LEN)
        System.arraycopy(body, 0, full, Protocol.CTRL_HEADER_LEN, bodyLen)
        return ControlCodec.parseFrame(full, full.size)
    }

    fun writeFrame(frame: ControlFrame) {
        val out = output ?: throw ProtocolException("连接未建立")
        out.write(ControlCodec.encode(frame))
        out.flush()
    }

    fun setSoTimeout(ms: Int) {
        socket?.soTimeout = ms
    }

    fun close() {
        try { socket?.close() } catch (_: Exception) {}
        socket = null; input = null; output = null
    }
}
