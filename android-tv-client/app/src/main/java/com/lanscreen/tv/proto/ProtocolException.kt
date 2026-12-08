package com.lanscreen.tv.proto

/** 协议层统一异常（解析/编解码/握手失败） */
class ProtocolException(message: String, cause: Throwable? = null) : Exception(message, cause)
