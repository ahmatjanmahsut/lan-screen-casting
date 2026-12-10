#!/usr/bin/env node
/**
 * LanScreen TV 调试日志接收服务器（无第三方依赖，Node ≥ 14）
 *
 * Android 端 AppLog 每 15s POST 增量：
 *   POST /upload?device=<设备型号>&session=<会话时间戳>&file=<文件名>&seq=<序号>
 *   body = raw UTF-8 文本块（512KB 分段，按序到达）
 *
 * 落盘规则：<root>/<device>/<session>/<file>.log 追加写入。
 * GET /health → 200 "ok"（本机自检用）。
 * GET /list → 最近收到的文件列表（排查用）。
 *
 * 用法：node log-receiver.js [--root <目录>] [--port 47890] [--host 0.0.0.0]
 */
'use strict';

const http = require('http');
const fs = require('fs');
const path = require('path');

function arg(name, def) {
  const i = process.argv.indexOf('--' + name);
  return i > 0 && process.argv[i + 1] ? process.argv[i + 1] : def;
}

const ROOT = path.resolve(arg('root', path.join(process.cwd(), 'tv-logs')));
const PORT = parseInt(arg('port', '47890'), 10);
const HOST = arg('host', '0.0.0.0');

function safeSeg(s) {
  // 只允许字母数字 ._ -（设备型号可能是中文 → 保留 CJK；其余路径字符全部替换）
  const cleaned = String(s || 'unknown').replace(/[\\/:*?"<>|\x00-\x1f]/g, '_').slice(0, 120);
  return cleaned === '.' || cleaned === '..' ? 'unknown' : cleaned;
}

function ensureDir(p) {
  fs.mkdirSync(p, { recursive: true });
}

const server = http.createServer((req, res) => {
  const url = new URL(req.url, 'http://x');
  if (req.method === 'GET' && url.pathname === '/health') {
    res.writeHead(200, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('ok');
    return;
  }
  if (req.method === 'GET' && url.pathname === '/list') {
    // 最近 20 个文件（按修改时间倒序）
    const out = [];
    try {
      for (const dev of fs.readdirSync(ROOT)) {
        const devDir = path.join(ROOT, dev);
        if (!fs.statSync(devDir).isDirectory()) continue;
        for (const ses of fs.readdirSync(devDir)) {
          const sesDir = path.join(devDir, ses);
          if (!fs.statSync(sesDir).isDirectory()) continue;
          for (const f of fs.readdirSync(sesDir)) {
            const fp = path.join(sesDir, f);
            const st = fs.statSync(fp);
            out.push({ device: dev, session: ses, file: f, bytes: st.size, mtime: st.mtime.toISOString() });
          }
        }
      }
    } catch (_) { /* 目录不存在时给空列表 */ }
    out.sort((a, b) => b.mtime.localeCompare(a.mtime));
    res.writeHead(200, { 'Content-Type': 'application/json; charset=utf-8' });
    res.end(JSON.stringify(out.slice(0, 20), null, 2));
    return;
  }
  if (req.method === 'POST' && url.pathname === '/upload') {
    const device = safeSeg(url.searchParams.get('device'));
    const session = safeSeg(url.searchParams.get('session'));
    const file = safeSeg(url.searchParams.get('file'));
    const dir = path.join(ROOT, device, session);
    try {
      ensureDir(dir);
      const target = path.join(dir, file + '.log');
      // 流式追加：chunk 按 seq 顺序到达（同一文件串行 POST），直接 append
      const ws = fs.createWriteStream(target, { flags: 'a' });
      let bytes = 0;
      req.on('data', (c) => { bytes += c.length; });
      req.pipe(ws);
      ws.on('finish', () => {
        console.log(`[${new Date().toISOString()}] ${device}/${session}/${file}.log +${bytes}B`);
        res.writeHead(200, { 'Content-Type': 'text/plain' });
        res.end('ok');
      });
      ws.on('error', (e) => {
        console.error(`[${new Date().toISOString()}] write error: ${e.message}`);
        res.writeHead(500, { 'Content-Type': 'text/plain' });
        res.end('write error');
      });
      req.on('error', () => {
        try { res.writeHead(400); res.end('bad request'); } catch (_) {}
      });
    } catch (e) {
      res.writeHead(500, { 'Content-Type': 'text/plain' });
      res.end('error: ' + e.message);
    }
    return;
  }
  res.writeHead(404, { 'Content-Type': 'text/plain' });
  res.end('not found');
});

ensureDir(ROOT);
server.listen(PORT, HOST, () => {
  console.log(`LanScreen log receiver listening on http://${HOST}:${PORT}`);
  console.log(`logs root: ${ROOT}`);
  console.log(`health:    http://127.0.0.1:${PORT}/health`);
});
