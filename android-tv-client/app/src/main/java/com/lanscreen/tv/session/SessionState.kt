package com.lanscreen.tv.session

/**
 * 客户端会话状态（协议 §14.2 Android TV 状态机）
 */
enum class SessionState {
    IDLE,            // 初始
    SCANNING,        // 扫描中
    CONNECTING,      // TCP 连接
    HANDSHAKE,       // HELLO/HELLO_ACK
    TRUST_PROMPT,    // 新 PC 指纹待确认
    PAIRING,         // 配对码/等待 PC 确认
    AUTH,            // AUTH_REQ 已发/等待 AUTH_OK
    STREAMING,       // 收流+解码中
    DEGRADED,        // 丢包/延迟劣化
    RECONNECTING,    // 断线退避重连
    CLOSED,          // 终态
}
