#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ws_probe.py -- 用纯标准库（不需要 websockets 库）直接打 slgclient 的 WS 服务端。

目的：在不启动 Cocos 客户端的情况下，验证你的 C++ 服务端的 WS 层 + 登录协议。

三种模式（对应客户端 GameConfig.devPlain 的两个状态）：
  plain  纯 JSON 文本帧（客户端 devPlain=true）—— 最简单，先打通这个
  gzip   gzip 压缩的二进制帧（半程：不加密）
  full   原始协议：JSON -> AES-128-CBC -> hex -> gzip（需要 pycryptodome，一般没装）

用法：
  # 1) 先自测：脚本自己起一个迷你服务端 + 连自己，验证 WS 编解码没问题
  python3 py/ws_probe.py --selftest

  # 2) 打你的服务端（plain 模式，客户端记得把 devPlain 改成 true）
  python3 py/ws_probe.py --url ws://127.0.0.1:8004 --mode plain

  # 3) 看 gzip 模式
  python3 py/ws_probe.py --url ws://127.0.0.1:8004 --mode gzip

输出是纯英文，避免 Windows 控制台 GBK 乱码。
"""
import argparse
import base64
import gzip
import hashlib
import json
import os
import socket
import struct
import sys
import threading
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
OP_CONT, OP_TEXT, OP_BIN, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA


# ---------------------------------------------------------------- WS 编解码
class WS:
    def __init__(self, sock, leftover=b""):
        self.sock = sock
        self.buf = leftover

    # ---- 客户端 → 服务端：必须加掩码 ----
    def send(self, payload: bytes, opcode: int = OP_TEXT):
        header = bytearray()
        header.append(0x80 | opcode)  # FIN=1
        n = len(payload)
        mask_bit = 0x80
        if n < 126:
            header.append(mask_bit | n)
        elif n < 65536:
            header.append(mask_bit | 126)
            header += struct.pack("!H", n)
        else:
            header.append(mask_bit | 127)
            header += struct.pack("!Q", n)
        mask = os.urandom(4)
        header += mask
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(bytes(header) + masked)

    def send_pong(self, payload: bytes):
        self.send(payload, OP_PONG)

    def _fill(self, n: int, deadline: float) -> bool:
        while len(self.buf) < n:
            remain = deadline - time.time()
            if remain <= 0:
                return False
            self.sock.settimeout(remain)
            try:
                chunk = self.sock.recv(65536)
            except socket.timeout:
                return False
            if not chunk:
                return False
            self.buf += chunk
        return True

    # ---- 服务端 → 客户端：不带掩码 ----
    def recv(self, timeout: float = 5.0):
        """返回 (opcode, payload) 或 (None, None) 表示超时/关闭。"""
        deadline = time.time() + timeout
        if not self._fill(2, deadline):
            return None, None
        b1, b2 = self.buf[0], self.buf[1]
        opcode = b1 & 0x0F
        masked = bool(b2 & 0x80)
        n = b2 & 0x7F
        pos = 2
        if n == 126:
            if not self._fill(pos + 2, deadline):
                return None, None
            n = struct.unpack("!H", self.buf[pos:pos + 2])[0]
            pos += 2
        elif n == 127:
            if not self._fill(pos + 8, deadline):
                return None, None
            n = struct.unpack("!Q", self.buf[pos:pos + 8])[0]
            pos += 8
        if masked:
            if not self._fill(pos + 4, deadline):
                return None, None
            mask = self.buf[pos:pos + 4]
            pos += 4
        if not self._fill(pos + n, deadline):
            return None, None
        payload = self.buf[pos:pos + n]
        if masked:
            payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.buf = self.buf[pos + n:]
        return opcode, payload


def ws_connect(host, port, path="/"):
    sock = socket.create_connection((host, port), timeout=5)
    key = base64.b64encode(os.urandom(16)).decode()
    req = (
        f"GET {path} HTTP/1.1\r\n"
        f"Host: {host}:{port}\r\n"
        f"Upgrade: websocket\r\n"
        f"Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {key}\r\n"
        f"Sec-WebSocket-Version: 13\r\n"
        f"\r\n"
    )
    sock.sendall(req.encode("ascii"))
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = sock.recv(4096)
        if not chunk:
            raise RuntimeError("server closed during handshake")
        buf += chunk
    head, _, rest = buf.partition(b"\r\n\r\n")
    first = head.split(b"\r\n")[0].decode("latin1")
    if "101" not in first:
        raise RuntimeError("handshake rejected: " + first + "\n" + head.decode("latin1", "replace"))
    # 校验 Sec-WebSocket-Accept：服务端 GUID/SHA1 算错时必须在这里报出来，
    # 否则 "101 OK" 什么都证明不了。
    expect = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
    got = ""
    for line in head.decode("latin1", "replace").split("\r\n")[1:]:
        if line.lower().startswith("sec-websocket-accept:"):
            got = line.split(":", 1)[1].strip()
    if got != expect:
        raise RuntimeError("bad Sec-WebSocket-Accept: got=%r expect=%r" % (got, expect))
    return WS(sock, rest)


def parse_url(url: str):
    assert url.startswith("ws://"), "only ws:// supported (no TLS)"
    rest = url[5:]
    if "/" in rest:
        hostport, path = rest.split("/", 1)
        path = "/" + path
    else:
        hostport, path = rest, "/"
    if ":" in hostport:
        host, port = hostport.rsplit(":", 1)
        port = int(port)
    else:
        host, port = hostport, 80
    return host, port, path


# ---------------------------------------------------------------- 协议编解码
def md5_hex(s: str) -> str:
    return hashlib.md5(s.encode("utf-8")).hexdigest()


def fake_hardware() -> str:
    h = "0123456789ABCDEF"
    out = []
    for i in range(36):
        if i in (8, 13, 18, 23):
            out.append("-")
        elif i == 14:
            out.append("8")
        else:
            out.append(h[int.from_bytes(os.urandom(1), "big") % 16])
    return "".join(out)


def build_login(username: str, password: str) -> dict:
    return {
        "name": "account.login",
        "seq": 1,
        "msg": {
            "username": username,
            "password": md5_hex(password),   # 客户端发的是 md5 后的 32 位小写 hex
            "hardware": fake_hardware(),
        },
    }


def encode_frame(obj: dict, mode: str):
    """返回 (opcode, payload_bytes)"""
    js = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
    if mode == "plain":
        return OP_TEXT, js
    if mode == "gzip":
        return OP_BIN, gzip.compress(js, mtime=0)
    raise RuntimeError("mode=full 需要 AES，本脚本不带；见 docs/login-wire.md 的 Decrypt 小节")


def decode_frame(opcode: int, payload: bytes, mode: str):
    if mode == "plain":
        if opcode == OP_TEXT:
            return payload.decode("utf-8", "replace")
        return payload.hex()
    # gzip 模式
    try:
        return gzip.decompress(payload).decode("utf-8", "replace")
    except Exception as e:
        return f"<not gzip: {e}> raw_hex={payload[:80].hex()}"


def hexdump(b: bytes, limit: int = 48) -> str:
    h = b[:limit].hex(" ")
    return h + (" ..." if len(b) > limit else "")


# ---------------------------------------------------------------- 客户端流程
def run_client(url: str, mode: str, username: str, password: str, wait: float):
    host, port, path = parse_url(url)
    print(f"[*] connect {host}:{port}{path}  mode={mode}")
    ws = ws_connect(host, port, path)
    print("[+] websocket handshake OK (HTTP 101)")

    print("[*] waiting for server handshake frame ...")
    op, data = ws.recv(wait)
    if op is None:
        print("[!] TIMEOUT: server never pushed handshake.")
        print("    client requires: {\"name\":\"handshake\",\"msg\":{\"key\":\"...\"}}")
        return 2
    text = decode_frame(op, data, mode)
    print(f"[+] handshake frame: opcode={op} len={len(data)}")
    print(f"    hex: {hexdump(data)}")
    print(f"    text: {text}")

    login = build_login(username, password)
    print("[*] send account.login:")
    print("    " + json.dumps(login, ensure_ascii=False))
    opcode, payload = encode_frame(login, mode)
    ws.send(payload, opcode)

    print("[*] waiting for response ...")
    got = 0
    failures = []
    while True:
        op, data = ws.recv(wait)
        if op is None:
            break
        if op == OP_PING:
            ws.send_pong(data)
            continue
        if op == OP_CLOSE:
            print(f"[+] server closed: {data.hex()}")
            break
        got += 1
        print(f"[+] frame#{got}: opcode={op} len={len(data)}")
        print(f"    hex: {hexdump(data)}")
        text = decode_frame(op, data, mode)
        print(f"    text: {text}")

        if mode == "plain" and op == OP_BIN:
            failures.append(f"frame#{got}: plain mode but server sent BINARY frame")
            continue
        try:
            obj = json.loads(text)
        except ValueError as e:
            failures.append(f"frame#{got}: not valid JSON ({e})")
            continue
        if isinstance(obj, dict) and obj.get("code", 0) != 0:
            failures.append(f"frame#{got}: code={obj.get('code')} name={obj.get('name')!r}")

    if got == 0:
        print("[!] no response frame before timeout")
        return 3
    if failures:
        for item in failures:
            print("[!] " + item)
        return 4
    print("[ OK ] all response frames valid, code=0")
    return 0


# ---------------------------------------------------------------- 自测（内置迷你服务端）
def run_selftest(mode: str):
    """起一个迷你 WS 服务端，连自己，验证编解码 + gzip 路径。"""
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    port = srv.getsockname()[1]
    errors = []

    def server():
        try:
            conn, _ = srv.accept()
            buf = b""
            while b"\r\n\r\n" not in buf:
                buf += conn.recv(4096)
            key = ""
            for line in buf.decode("latin1").split("\r\n"):
                if line.lower().startswith("sec-websocket-key:"):
                    key = line.split(":", 1)[1].strip()
            accept = base64.b64encode(
                hashlib.sha1((key + GUID).encode()).digest()).decode()
            conn.sendall((
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode())
            wss = WS(conn)
            # 推 handshake
            hs = {"name": "handshake", "msg": {"key": "0123456789abcdef"}}
            op, payload = encode_frame(hs, mode)
            wss.send(payload, op)
            # 收登录
            op, data = wss.recv(3)
            if op is None:
                errors.append("server: no login frame")
            else:
                text = decode_frame(op, data, mode)
                # 回一个响应
                rsp = {"name": "account.login", "seq": 1, "code": 0,
                       "msg": {"session": "session-abc", "uid": 1}}
                op2, p2 = encode_frame(rsp, mode)
                wss.send(p2, op2)
                print("[selftest-server] got login frame:")
                print("    " + text)
            time.sleep(0.1)
            conn.close()
        except Exception as e:
            errors.append(f"server error: {e}")
        finally:
            srv.close()

    t = threading.Thread(target=server, daemon=True)
    t.start()

    print(f"[*] selftest mode={mode} port={port}")
    rc = run_client(f"ws://127.0.0.1:{port}", mode, "testuser", "123456", 3.0)
    t.join(timeout=3)
    if errors:
        print("[!] server side errors:", errors)
        return 1
    print(f"[*] selftest {'PASSED' if rc == 0 else 'FAILED'} (client rc={rc})")
    return rc


def main():
    ap = argparse.ArgumentParser(description="probe slgclient websocket server")
    ap.add_argument("--url", default="ws://127.0.0.1:8004")
    ap.add_argument("--mode", choices=["plain", "gzip", "full"], default="plain")
    ap.add_argument("--user", default="testuser")
    ap.add_argument("--password", default="123456")
    ap.add_argument("--wait", type=float, default=5.0, help="seconds to wait per frame")
    ap.add_argument("--selftest", action="store_true", help="run built-in mini server and probe it")
    a = ap.parse_args()

    if a.mode == "full":
        print("[!] mode=full 需要 AES-128-CBC + hex，本脚本没带（无 pycryptodome）。")
        print("    先用 --mode plain（客户端 GameConfig.devPlain=true）或 --mode gzip 验证 WS 层。")
        print("    full 的解密步骤见 docs/login-wire.md。")
        return 1

    try:
        if a.selftest:
            return run_selftest(a.mode)
        return run_client(a.url, a.mode, a.user, a.password, a.wait)
    except KeyboardInterrupt:
        return 130
    except Exception as e:
        print(f"[!] {type(e).__name__}: {e}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
