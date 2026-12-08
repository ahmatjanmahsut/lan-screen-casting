#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
LanScreen 假 PC 端（协议验证 harness）。

功能：
  1. UDP 47820：应答电视的 PROBE → 回 ANNOUNCE（让电视发现"FakePC"）
  2. TCP 47821：接受控制连接，完整解析并打印收到的帧
     （预期 MSG_HELLO = 0x01，含 DEVICE_ID / EPH_PUB / NONCE / IDENTITY_PUB 等 TLV）

用途：在不依赖 Windows 端（需 MSVC 才能编译）的情况下，真机验证
"身份密钥初始化 → HELLO 发出" 这条曾经断掉的链路。

帧格式（全小端）：
  控制：| magic u16 | version u8 | type u8 | bodyLen u32 | seq u32 | flags u8 | reserved u8 | status u16 |
  发现：| magic u32("LSD1") | version u8 | type u8 | bodyLen u16 | requestId u32 |
  TLV：u16 tag + u16 len + value[len]
"""
import socket
import struct
import threading
import time

TCP_PORT = 47821
UDP_PORT = 47820

DISC_MAGIC = 0x4C534431          # "LSD1"
DISC_HEADER_LEN = 12
DISC_TYPE_PROBE = 1
DISC_TYPE_ANNOUNCE = 2

CTRL_HEADER_LEN = 16

# TLV tag
TAG_PROTO_MIN = 0x0001
TAG_PROTO_MAX = 0x0002
TAG_DEVICE_ID = 0x0003
TAG_DEVICE_NAME = 0x0004
TAG_EPH_PUB = 0x0008
TAG_NONCE = 0x0009
TAG_CAPS = 0x000A
TAG_CONSENT = 0x000C
TAG_MEDIA_PORT = 0x0015
TAG_FINGERPRINT = 0x001E
TAG_IDENTITY_PUB = 0x001C

MSG_NAMES = {
    0x01: "HELLO", 0x02: "HELLO_ACK", 0x03: "PAIR_CONFIRM", 0x04: "PAIR_RESULT",
    0x05: "AUTH_REQ", 0x06: "AUTH_OK", 0x07: "AUTH_FAIL",
    0x20: "PING", 0x22: "RESUME_REQ",
}

SERVER_ID = bytes(range(0x10, 0x20))            # 16B 假 server_id
ALIAS = "FakePC"
PROTO_MIN = 1
PROTO_MAX = 1
FINGERPRINT = bytes((i * 7 + 3) & 0xFF for i in range(32))   # 32B 假指纹


def log(msg: str):
    print(f"[{time.strftime('%H:%M:%S')}] {msg}", flush=True)


def tlv(tag: int, val: bytes) -> bytes:
    return struct.pack("<HH", tag, len(val)) + val


def u16v(v: int) -> bytes:
    return struct.pack("<H", v)


def build_announce(request_id: int) -> bytes:
    body = (tlv(TAG_DEVICE_ID, SERVER_ID)
            + tlv(TAG_DEVICE_NAME, ALIAS.encode("utf-8"))
            + tlv(TAG_PROTO_MIN, u16v(PROTO_MIN))
            + tlv(TAG_PROTO_MAX, u16v(PROTO_MAX))
            + tlv(TAG_MEDIA_PORT, u16v(TCP_PORT))
            + tlv(TAG_FINGERPRINT, FINGERPRINT)
            + tlv(TAG_CONSENT, b"\x00"))
    head = struct.pack("<IBBHI", DISC_MAGIC, 1, DISC_TYPE_ANNOUNCE, len(body), request_id)
    return head + body


def parse_tlv(body: bytes):
    out = []
    i = 0
    while i + 4 <= len(body):
        tag, ln = struct.unpack_from("<HH", body, i)
        i += 4
        out.append((tag, body[i:i + ln]))
        i += ln
    return out


def udp_loop():
    srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("", UDP_PORT))
    log(f"UDP 发现服务已监听 :{UDP_PORT}（等待 PROBE → 回 ANNOUNCE）")
    while True:
        try:
            data, addr = srv.recvfrom(2048)
            if len(data) < DISC_HEADER_LEN:
                continue
            magic, version, ptype, body_len, req_id = struct.unpack_from("<IBBHI", data, 0)
            if magic != DISC_MAGIC or version != 1:
                continue
            if ptype == DISC_TYPE_PROBE:
                ann = build_announce(req_id)
                srv.sendto(ann, addr)
                log(f"UDP: 收到 {addr[0]} 的 PROBE → 已回 ANNOUNCE(alias={ALIAS})")
            else:
                log(f"UDP: 收到 {addr[0]} 的 type={ptype}")
        except Exception as e:
            log(f"UDP 异常: {e!r}")
            time.sleep(1)


def dump_frame(peer: str, head: bytes, body: bytes):
    magic, version, mtype = struct.unpack_from("<HBB", head, 0)
    body_len, seq = struct.unpack_from("<II", head, 4)
    flags, reserved, status = struct.unpack_from("<BBH", head, 12)
    name = MSG_NAMES.get(mtype, "0x%02X" % mtype)
    log(f"{peer} 收到帧: type={name} version={version} seq={seq} "
        f"flags=0x{flags:02X} status={status} bodyLen={len(body)}")
    if mtype == 0x01:
        for tag, val in parse_tlv(body):
            tn = {TAG_PROTO_MIN: "PROTO_MIN", TAG_PROTO_MAX: "PROTO_MAX",
                  TAG_DEVICE_ID: "DEVICE_ID", TAG_EPH_PUB: "EPH_PUB(65B)",
                  TAG_NONCE: "NONCE", TAG_CAPS: "CAPS",
                  TAG_MEDIA_PORT: "MEDIA_PORT", TAG_IDENTITY_PUB: "IDENTITY_PUB(65B)"}.get(
                tag, "0x%04X" % tag)
            shown = val.hex() if len(val) <= 72 else val[:72].hex() + "…"
            extra = ""
            if tag in (TAG_PROTO_MIN, TAG_PROTO_MAX, TAG_MEDIA_PORT) and len(val) == 2:
                extra = f" = {struct.unpack('<H', val)[0]}"
            if tag == TAG_CAPS and len(val) == 8:
                extra = f" = 0x{struct.unpack('<Q', val)[0]:X}"
            log(f"    TLV {tn:18s} len={len(val):3d} {shown}{extra}")
    else:
        log("    body:", body.hex()[:256] if body else "(空)")


def handle(conn, addr):
    peer = f"{addr[0]}:{addr[1]}"
    log(f"接受控制连接 {peer}")
    try:
        head = b""
        while len(head) < CTRL_HEADER_LEN:
            chunk = conn.recv(CTRL_HEADER_LEN - len(head))
            if not chunk:
                log(f"{peer} 未发送任何数据即断开")
                return
            head += chunk
        body_len = struct.unpack_from("<I", head, 4)[0]
        body = b""
        while len(body) < body_len:
            chunk = conn.recv(min(65536, body_len - len(body)))
            if not chunk:
                break
            body += chunk
        dump_frame(peer, head, body)
        time.sleep(6)   # 保持连接，模拟服务端确认弹窗阶段
    except Exception as e:
        log(f"{peer} 连接异常: {e!r}")
    finally:
        try:
            conn.close()
        except Exception:
            pass


def tcp_loop():
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("", TCP_PORT))
    srv.listen(8)
    log(f"TCP 控制服务已监听 :{TCP_PORT}（等待 Android 客户端发起 HELLO）")
    while True:
        conn, addr = srv.accept()
        threading.Thread(target=handle, args=(conn, addr), daemon=True).start()


if __name__ == "__main__":
    threading.Thread(target=udp_loop, daemon=True).start()
    try:
        tcp_loop()
    except KeyboardInterrupt:
        pass
