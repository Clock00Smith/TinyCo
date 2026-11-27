#!/usr/bin/env python3
"""TinyCo WebSocket 客户端 / 冒烟测试。

当前协议（对齐 slgclient）：

    服务端握手后先推  {"name":"handshake","msg":{"key":"<hex>"}}
    客户端请求        {"name":"echo","seq":7,"msg":{...}}      ← 或 {"cmd":1000,...}
    服务端回包        {"name":"echo","seq":7,"code":0,"msg":{...}}

用法：

    python3 py/wsclient.py                    # 8 帧，按 cmd 路由
    python3 py/wsclient.py --use-name         # 按 name 路由
    python3 py/wsclient.py --use-name --name account.login
    python3 py/wsclient.py --fragment         # 每个包拆成两个 WS 分片
    python3 py/wsclient.py --ping             # ping / pong
    python3 py/wsclient.py --bad-json         # 非法 JSON → code=-2
    python3 py/wsclient.py --unknown-cmd      # 未注册路由 → code=-3
    python3 py/wsclient.py --bad-handshake    # 非法握手 → 400

退出码：0 全部通过；1 校验失败；2 连接/协议错误。
"""

import argparse
import base64
import hashlib
import json
import os
import socket
import struct
import sys
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

OP_CONTINUATION = 0x0
OP_TEXT = 0x1
OP_BINARY = 0x2
OP_CLOSE = 0x8
OP_PING = 0x9
OP_PONG = 0xA

CODE_OK = 0
CODE_BAD_REQUEST = -2
CODE_UNKNOWN = -3


class ProtocolError(RuntimeError):
    pass


def encode_frame(opcode, payload, fin=True):
    """客户端发出的帧必须带 mask。"""
    head = bytearray([(0x80 if fin else 0x00) | opcode])
    length = len(payload)
    if length < 126:
        head.append(0x80 | length)
    elif length < 65536:
        head.append(0x80 | 126)
        head += struct.pack(">H", length)
    else:
        head.append(0x80 | 127)
        head += struct.pack(">Q", length)
    key = os.urandom(4)
    head += key
    return bytes(head) + bytes(byte ^ key[i % 4] for i, byte in enumerate(payload))


class Framer:
    """按帧切分，处理粘包和半包。"""

    def __init__(self, sock):
        self._sock = sock
        self._buffer = bytearray()

    def _need(self, size):
        while len(self._buffer) < size:
            chunk = self._sock.recv(65536)
            if not chunk:
                raise ProtocolError("连接在帧中间被关闭")
            self._buffer.extend(chunk)

    def read(self):
        self._need(2)
        first, second = self._buffer[0], self._buffer[1]
        if second & 0x80:
            raise ProtocolError("服务端发出的帧不应带 mask")
        fin = bool(first & 0x80)
        opcode = first & 0x0F
        length = second & 0x7F
        pos = 2
        if length == 126:
            self._need(4)
            length = struct.unpack(">H", self._buffer[2:4])[0]
            pos = 4
        elif length == 127:
            self._need(10)
            length = struct.unpack(">Q", self._buffer[2:10])[0]
            pos = 10
        self._need(pos + length)
        payload = bytes(self._buffer[pos:pos + length])
        del self._buffer[:pos + length]
        return opcode, fin, payload


def handshake(sock, host, port, path="/"):
    key = base64.b64encode(os.urandom(16)).decode("ascii")
    request = (
        "GET {} HTTP/1.1\r\n"
        "Host: {}:{}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: {}\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n"
    ).format(path, host, port, key)
    sock.sendall(request.encode("ascii"))

    buffer = b""
    while b"\r\n\r\n" not in buffer:
        chunk = sock.recv(4096)
        if not chunk:
            raise ProtocolError("握手阶段连接被关闭")
        buffer += chunk
    raw_head, rest = buffer.split(b"\r\n\r\n", 1)
    lines = raw_head.decode("latin-1").split("\r\n")

    if " 101 " not in lines[0]:
        return False, lines[0], rest

    expected = base64.b64encode(
        hashlib.sha1((key + GUID).encode("ascii")).digest()
    ).decode("ascii")
    accept = ""
    for line in lines[1:]:
        name, _, value = line.partition(":")
        if name.strip().lower() == "sec-websocket-accept":
            accept = value.strip()
    if accept != expected:
        raise ProtocolError("Sec-WebSocket-Accept 不匹配: {} != {}".format(accept, expected))
    return True, lines[0], rest


def read_json(framer):
    opcode, fin, payload = framer.read()
    if opcode == OP_CLOSE:
        raise ProtocolError("服务端发来 close: {}".format(payload.hex()))
    if not fin:
        raise ProtocolError("回包不是单帧: opcode={}".format(opcode))
    try:
        return json.loads(payload)
    except ValueError as error:
        raise ProtocolError("回包不是合法 JSON: {} ({!r})".format(error, payload[:80]))


def open_ws(args):
    """连上并吃掉服务端握手后推的那一帧（如果它推了）。"""
    sock = socket.create_connection((args.host, args.port), timeout=args.timeout)
    sock.settimeout(args.timeout)
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    ok, status, leftover = handshake(sock, args.host, args.port, args.path)
    if not ok:
        sock.close()
        raise ProtocolError("握手被拒绝: {}".format(status))
    framer = Framer(sock)
    if leftover:
        framer._buffer.extend(leftover)

    # 握手帧是可选的：给 0.3s，收不到就继续（兼容不推握手的服务端）。
    previous = sock.gettimeout()
    sock.settimeout(0.3)
    try:
        push = read_json(framer)
        if push.get("name") != "handshake":
            raise ProtocolError("预期的握手帧不是 handshake: {}".format(push))
    except (socket.timeout, TimeoutError):
        pass
    finally:
        sock.settimeout(previous)
    return sock, framer


def send_message(sock, text, fragment=False, opcode=OP_TEXT):
    payload = text.encode("utf-8")
    if fragment:
        cut = max(1, len(payload) // 2)
        sock.sendall(encode_frame(opcode, payload[:cut], fin=False))
        sock.sendall(encode_frame(OP_CONTINUATION, payload[cut:], fin=True))
    else:
        sock.sendall(encode_frame(opcode, payload))


def read_reply(framer, seq):
    """读到属于本请求的回包为止；顺手丢掉服务端主动推的消息。"""
    while True:
        reply = read_json(framer)
        if reply.get("seq") != seq:
            continue
        return reply


def route_of(args):
    return args.name if args.use_name else args.msgid


def run_echo(args):
    sock, framer = open_ws(args)
    results = []
    for index in range(args.count):
        seq = index + 1
        data = {"seq": seq, "pad": "x" * args.payload_size}
        request = {"seq": seq, "uid": 1, "msg": data}
        if args.use_name:
            request["name"] = args.name
        else:
            request["cmd"] = args.msgid

        start = time.perf_counter()
        send_message(sock, json.dumps(request, separators=(",", ":")), args.fragment)
        reply = read_reply(framer, seq)
        rtt = (time.perf_counter() - start) * 1000.0

        ok = reply.get("seq") == seq and reply.get("code") == CODE_OK and reply.get("msg") == data
        if args.use_name:
            ok = ok and reply.get("name") == args.name
        results.append({"seq": seq, "rtt_ms": rtt, "ok": ok, "reply": reply})

    sock.sendall(encode_frame(OP_CLOSE, b"\x03\xe8"))
    sock.close()

    failed = [item for item in results if not item["ok"]]
    rtts = sorted(item["rtt_ms"] for item in results)
    return {
        "mode": "name" if args.use_name else ("fragment" if args.fragment else "cmd"),
        "frames": args.count,
        "ok": len(results) - len(failed),
        "failed": len(failed),
        "bad": [item["reply"] for item in failed],
        "rtt_ms": {"min": rtts[0], "p50": rtts[len(rtts) // 2], "max": rtts[-1]},
    }


def run_ping(args):
    sock, framer = open_ws(args)
    payload = b"ping-payload"
    sock.sendall(encode_frame(OP_PING, payload))
    opcode, fin, reply = framer.read()
    sock.close()
    ok = opcode == OP_PONG and reply == payload
    return {"mode": "ping", "frames": 1, "ok": 1 if ok else 0, "failed": 0 if ok else 1,
            "bad": [], "rtt_ms": {"min": 0.0, "p50": 0.0, "max": 0.0}}


def run_bad_json(args):
    sock, framer = open_ws(args)
    send_message(sock, '{"name":"echo","msg":')
    reply = read_json(framer)
    sock.close()
    ok = reply.get("code") == CODE_BAD_REQUEST
    return {"mode": "bad-json", "frames": 1, "ok": 1 if ok else 0, "failed": 0 if ok else 1,
            "bad": [] if ok else [reply], "rtt_ms": {"min": 0.0, "p50": 0.0, "max": 0.0}}


def run_unknown_cmd(args):
    sock, framer = open_ws(args)
    if args.use_name:
        send_message(sock, '{"name":"no.such.route","seq":3,"msg":{}}')
    else:
        send_message(sock, '{"cmd":9999,"seq":3,"msg":{}}')
    reply = read_json(framer)
    sock.close()
    ok = reply.get("code") == CODE_UNKNOWN
    return {"mode": "unknown", "frames": 1, "ok": 1 if ok else 0, "failed": 0 if ok else 1,
            "bad": [] if ok else [reply], "rtt_ms": {"min": 0.0, "p50": 0.0, "max": 0.0}}


def run_bad_handshake(args):
    sock = socket.create_connection((args.host, args.port), timeout=args.timeout)
    sock.settimeout(args.timeout)
    sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
    buffer = b""
    try:
        while b"\r\n\r\n" not in buffer:
            chunk = sock.recv(4096)
            if not chunk:
                break
            buffer += chunk
    finally:
        sock.close()
    status = buffer.split(b"\r\n", 1)[0].decode("latin-1")
    ok = status.startswith("HTTP/1.1 400")
    return {"mode": "bad-handshake", "frames": 1, "ok": 1 if ok else 0,
            "failed": 0 if ok else 1, "bad": [], "status": status,
            "rtt_ms": {"min": 0.0, "p50": 0.0, "max": 0.0}}


def main(argv=None):
    parser = argparse.ArgumentParser(description="TinyCo WebSocket 客户端：握手、帧、信封、ping/pong。")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8081)
    parser.add_argument("--path", default="/")
    parser.add_argument("--msgid", type=int, default=1000)
    parser.add_argument("--name", default="echo", help="--use-name 时的路由名")
    parser.add_argument("--count", type=int, default=8)
    parser.add_argument("--payload-size", type=int, default=32)
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("--use-name", action="store_true", help="用 name 而不是 cmd 路由")
    parser.add_argument("--fragment", action="store_true", help="每个包拆成两个 WS 分片")
    parser.add_argument("--ping", action="store_true")
    parser.add_argument("--bad-json", action="store_true")
    parser.add_argument("--unknown-cmd", action="store_true")
    parser.add_argument("--bad-handshake", action="store_true")
    args = parser.parse_args(argv)

    try:
        if args.bad_handshake:
            report = run_bad_handshake(args)
        elif args.bad_json:
            report = run_bad_json(args)
        elif args.unknown_cmd:
            report = run_unknown_cmd(args)
        elif args.ping:
            report = run_ping(args)
        else:
            report = run_echo(args)
    except (OSError, ProtocolError) as error:
        print("连接/协议失败: {}: {}".format(type(error).__name__, error), file=sys.stderr)
        return 2

    print("mode={} route={} frames={} ok={} failed={}".format(
        report["mode"], route_of(args), report["frames"], report["ok"], report["failed"]))
    if report.get("status"):
        print("  握手响应: {}".format(report["status"]))
    for item in report.get("bad", []):
        print("  异常回包: {}".format(json.dumps(item, ensure_ascii=False)))
    if report["failed"]:
        return 1
    if report["mode"] in ("cmd", "name", "fragment"):
        print("  RTT min={:.3f} p50={:.3f} max={:.3f} ms".format(
            report["rtt_ms"]["min"], report["rtt_ms"]["p50"], report["rtt_ms"]["max"]))
    print("[ OK ] 通过")
    return 0


if __name__ == "__main__":
    sys.exit(main())
