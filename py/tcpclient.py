#!/usr/bin/env python3
"""TinyCo 协议客户端 / 冒烟测试。

按 tinyserver 的 Packet 头收发，默认打到 CppHandler（msgid 1000，echo body）。

协议头是 8 个 int32、共 32 字节：

    svrtype, svrid, msgid, data_len, uid, seq, version, result

其中**只有 data_len 走网络序（大端）**，其余字段按主机序透传 —— 见
tinyserver/mydriver.cpp 的 ParseHead 和 tinyserver/msg_context.cpp 的 EncodeReply。

用法：

    python3 py/tcpclient.py                          # 8 帧流水线，校验 echo
    python3 py/tcpclient.py --count 64 --payload-size 256
    python3 py/tcpclient.py --sequential             # 一问一答

校验的是「回包 body 等于请求 body」，所以只适用于 echo 型 handler（当前 CppHandler）。

退出码：0 全部通过；1 有不匹配；2 连接/协议错误。
"""

import argparse
import json
import math
import socket
import struct
import sys
import time

HEADER_SIZE = 32
MAX_BODY = 65536

# 8 个 int32：除 data_len 外都是主机序（x86 小端）。
HOST_ORDER = struct.Struct("<8i")
DATA_LEN = struct.Struct(">i")


class ProtocolError(RuntimeError):
    pass


def encode_frame(msgid, seq, body=b"", uid=0, svrtype=0, svrid=0, version=0):
    head = bytearray(HOST_ORDER.pack(svrtype, svrid, msgid, 0, uid, seq, version, 0))
    head[12:16] = DATA_LEN.pack(len(body))
    return bytes(head) + body


def decode_head(head):
    if len(head) != HEADER_SIZE:
        raise ProtocolError("头长度不是 {} 字节".format(HEADER_SIZE))
    fields = HOST_ORDER.unpack(head)
    data_len = DATA_LEN.unpack_from(head, 12)[0]
    return {
        "svrtype": fields[0],
        "svrid": fields[1],
        "msgid": fields[2],
        "data_len": data_len,
        "uid": fields[4],
        "seq": fields[5],
        "version": fields[6],
        "result": fields[7],
    }


class FrameStream:
    """按 32 字节头 + data_len 字节 body 切帧，处理粘包和半包。"""

    def __init__(self, sock):
        self._sock = sock
        self._buffer = bytearray()

    def _read_exactly(self, size):
        while len(self._buffer) < size:
            chunk = self._sock.recv(max(4096, size - len(self._buffer)))
            if not chunk:
                return None
            self._buffer.extend(chunk)
        out = bytes(self._buffer[:size])
        del self._buffer[:size]
        return out

    def read_frame(self):
        head = self._read_exactly(HEADER_SIZE)
        if head is None:
            return None
        parsed = decode_head(head)
        if parsed["data_len"] < 0 or parsed["data_len"] > MAX_BODY:
            raise ProtocolError("回包 data_len 非法: {}".format(parsed["data_len"]))
        body = b""
        if parsed["data_len"]:
            body = self._read_exactly(parsed["data_len"])
            if body is None:
                raise ProtocolError("连接在 body 中间断开")
        parsed["body"] = body
        return parsed


def make_payload(seq, size):
    """每个 seq 的 body 都不一样，这样串包（回错帧）一定会被校验出来。"""
    seed = "seq-{:04d}-".format(seq).encode("ascii")
    if size <= len(seed):
        return seed[:size]
    repeated = (seed * (size // len(seed) + 1))[:size]
    return repeated


def percentile(ordered, fraction):
    return ordered[max(0, math.ceil(fraction * len(ordered)) - 1)]


def summarize(samples):
    if not samples:
        return None
    ordered = sorted(samples)
    return {
        "samples": len(ordered),
        "mean": sum(ordered) / len(ordered),
        "p50": percentile(ordered, 0.50),
        "p95": percentile(ordered, 0.95),
        "max": ordered[-1],
    }


def positive_int(text):
    value = int(text)
    if value <= 0:
        raise argparse.ArgumentTypeError("必须大于 0")
    return value


def positive_seconds(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("必须是大于 0 的有限秒数")
    return value


def make_parser():
    parser = argparse.ArgumentParser(description="TinyCo 协议客户端：校验 Packet 收发和 handler 回包。")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=positive_int, default=8080)
    parser.add_argument("--msgid", type=int, default=1000, help="默认打到 CppHandler")
    parser.add_argument("--count", type=positive_int, default=8, help="发送帧数")
    parser.add_argument("--payload-size", type=positive_int, default=32, help="每帧 body 字节数")
    parser.add_argument("--uid", type=int, default=1)
    parser.add_argument("--sequential", action="store_true", help="一问一答；默认全部发完再收")
    parser.add_argument("--timeout", type=positive_seconds, default=2.0)
    parser.add_argument("--json", action="store_true", help="输出 JSON")
    return parser


def parse_args(argv=None):
    parser = make_parser()
    args = parser.parse_args(argv)
    if args.port > 65535:
        parser.error("port 不能大于 65535")
    if args.payload_size > MAX_BODY:
        parser.error("payload-size 不能大于 {}, 服务端只收这么大".format(MAX_BODY))
    return args


def run(args):
    payloads = {seq: make_payload(seq, args.payload_size) for seq in range(1, args.count + 1)}
    frames = {seq: encode_frame(args.msgid, seq, payloads[seq], uid=args.uid) for seq in payloads}
    sent_at = {}
    results = []
    order = list(range(1, args.count + 1))

    with socket.create_connection((args.host, args.port), timeout=args.timeout) as sock:
        sock.settimeout(args.timeout)
        # 一问一答 / 小包流水线都是"写一个小包等一个回包"，不开会撞 Nagle + delayed ACK。
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        stream = FrameStream(sock)

        if not args.sequential:
            for seq in order:
                sock.sendall(frames[seq])
                sent_at[seq] = time.perf_counter()

        for index in range(args.count):
            if args.sequential:
                seq = order[index]
                sock.sendall(frames[seq])
                sent_at[seq] = time.perf_counter()
            reply = stream.read_frame()

            if reply is None:
                raise ProtocolError("服务端提前关闭连接，已收 {} 帧".format(len(results)))

            now = time.perf_counter()
            result = {
                "seq": reply["seq"],
                "msgid": reply["msgid"],
                "result": reply["result"],
                "body_ok": reply["body"] == payloads.get(reply["seq"]),
                "rtt_ms": (now - sent_at[reply["seq"]]) * 1000.0 if reply["seq"] in sent_at else None,
            }
            if result["rtt_ms"] is None:
                result["error"] = "收到未知 seq"
            elif result["seq"] <= 0 or result["msgid"] != args.msgid:
                result["error"] = "头字段不匹配"
            elif result["result"] != 0:
                result["error"] = "result={}".format(result["result"])
            elif not result["body_ok"]:
                result["error"] = "body 不匹配（串包？）"
            results.append(result)

    failed = [item for item in results if item.get("error")]
    return {
        "target": "{}:{}".format(args.host, args.port),
        "msgid": args.msgid,
        "frames": args.count,
        "payload_bytes": args.payload_size,
        "mode": "sequential" if args.sequential else "pipeline",
        "ok": len(results) - len(failed),
        "failed": len(failed),
        "errors": [
            {"seq": item["seq"], "error": item["error"], "rtt_ms": item["rtt_ms"]} for item in failed
        ],
        "rtt_ms": summarize([item["rtt_ms"] for item in results if item["rtt_ms"] is not None]),
    }


def print_report(report):
    print("目标: {}  msgid={}  frames={}  body={} B  mode={}".format(
        report["target"], report["msgid"], report["frames"], report["payload_bytes"], report["mode"]
    ))
    summary = report["rtt_ms"]
    text = "N/A" if summary is None else "mean={:.3f} p50={:.3f} p95={:.3f} max={:.3f} ms".format(
        summary["mean"], summary["p50"], summary["p95"], summary["max"]
    )
    if report["failed"]:
        print("[FAIL] {}/{} 通过；RTT {}".format(report["ok"], report["frames"], text))
        for item in report["errors"]:
            print("  seq={} {} (rtt={:.3f} ms)".format(item["seq"], item["error"], item["rtt_ms"] or 0.0))
    else:
        print("[ OK ] {}/{} 通过；RTT {}".format(report["ok"], report["frames"], text))


def main(argv=None):
    args = parse_args(argv)
    try:
        report = run(args)
    except KeyboardInterrupt:
        print("已中断", file=sys.stderr)
        return 130
    except (OSError, ProtocolError) as error:
        print("连接/协议失败: {}: {}".format(type(error).__name__, error), file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print_report(report)
    return 0 if report["failed"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
