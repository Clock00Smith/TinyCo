import argparse
import asyncio
import contextlib
import json
import math
import socket
import struct
import sys
import time
from collections import Counter
from dataclasses import dataclass, field


@dataclass
class ConnectionResult:
    connected: bool = False
    ready: bool = False
    connect_ms: float = 0.0
    sent_frames: int = 0
    sent_bytes: int = 0
    received_frames: int = 0
    received_bytes: int = 0
    rtt_ms: list = field(default_factory=list)
    error: str = ""


def positive_int(text):
    value = int(text)
    if value <= 0:
        raise argparse.ArgumentTypeError("必须大于 0")
    return value


def nonnegative_int(text):
    value = int(text)
    if value < 0:
        raise argparse.ArgumentTypeError("不能小于 0")
    return value


def positive_seconds(text):
    value = float(text)
    if not math.isfinite(value) or value <= 0:
        raise argparse.ArgumentTypeError("必须是大于 0 的有限秒数")
    return value


def make_parser():
    parser = argparse.ArgumentParser(description="TCP 并发基准；send 测发送，echo 测完整原样响应。")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=positive_int, default=8080)
    parser.add_argument("--mode", choices=("send", "echo"), default="send")
    parser.add_argument("--format", choices=("packet", "raw"), default="packet")
    parser.add_argument("--connections", type=positive_int, default=8)
    parser.add_argument("--messages", type=positive_int, default=100, help="每连接的测量帧数")
    parser.add_argument("--warmup", type=nonnegative_int, default=5, help="每连接预热帧数，不计入结果")
    parser.add_argument("--payload-size", type=positive_int, default=64, help="消息体字节数，不含 32 字节包头")
    parser.add_argument("--batch-size", type=positive_int, default=32, help="send 模式每次提交的帧数")
    parser.add_argument("--timeout", type=positive_seconds, default=3.0, help="连接及单次操作超时秒数")
    parser.add_argument("--json", action="store_true", help="输出 JSON 汇总")
    return parser


def parse_args(argv=None):
    parser = make_parser()
    args = parser.parse_args(argv)
    if args.port > 65535:
        parser.error("port 不能大于 65535")
    if not args.host:
        parser.error("host 不能为空")
    if args.payload_size > 4 * 1024 * 1024:
        parser.error("payload-size 不能超过 4 MiB")
    if (args.payload_size + 32) * args.batch_size > 16 * 1024 * 1024:
        parser.error("单批发送不能超过 16 MiB，请减小 batch-size")
    return args


def make_frame(payload_size, packet_format):
    pattern = bytes(range(256))
    payload = pattern * (payload_size // len(pattern)) + pattern[:payload_size % len(pattern)]
    if packet_format == "raw":
        return payload
    if packet_format != "packet":
        raise ValueError("unsupported frame format")
    return struct.pack("!8i", 0, 0, 0, payload_size, 0, 0, 0, 0) + payload


def latency_summary(samples):
    if not samples:
        return None
    ordered = sorted(samples)

    def percentile(fraction):
        return ordered[max(0, math.ceil(fraction * len(ordered)) - 1)]

    return {
        "samples": len(ordered),
        "mean": sum(ordered) / len(ordered),
        "p50": percentile(0.50),
        "p95": percentile(0.95),
        "p99": percentile(0.99),
        "max": ordered[-1],
    }


async def close_writer(writer):
    writer.close()
    with contextlib.suppress(OSError, asyncio.TimeoutError):
        await asyncio.wait_for(writer.wait_closed(), timeout=1.0)


async def open_client(args, result, opened_sessions):
    start = time.perf_counter_ns()
    try:
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection(args.host, args.port), timeout=args.timeout
        )
    except (OSError, asyncio.TimeoutError) as error:
        result.error = "connect: {}: {}".format(type(error).__name__, error)
        return None
    opened_sessions.append((reader, writer))
    try:
        writer.get_extra_info("socket").setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    except OSError as error:
        result.error = "connect: {}: {}".format(type(error).__name__, error)
        await close_writer(writer)
        return None
    result.connected = True
    result.connect_ms = (time.perf_counter_ns() - start) / 1_000_000
    return reader, writer


async def exchange(reader, writer, frame, result, measured):
    writer.write(frame)
    await writer.drain()
    if measured:
        result.sent_frames += 1
        result.sent_bytes += len(frame)
    response = await reader.readexactly(len(frame))
    if response != frame:
        raise ValueError("响应不是完整的原样 echo")
    if measured:
        result.received_frames += 1
        result.received_bytes += len(response)


async def exercise(args, session, result, frame, messages, measured):
    reader, writer = session
    phase = "measure" if measured else "warmup"
    try:
        if args.mode == "echo":
            for _ in range(messages):
                start = time.perf_counter_ns()
                await asyncio.wait_for(
                    exchange(reader, writer, frame, result, measured), timeout=args.timeout
                )
                if measured:
                    result.rtt_ms.append((time.perf_counter_ns() - start) / 1_000_000)
        else:
            batch = frame * args.batch_size
            remaining = messages
            while remaining:
                count = min(args.batch_size, remaining)
                writer.write(batch if count == args.batch_size else frame * count)
                await asyncio.wait_for(writer.drain(), timeout=args.timeout)
                if measured:
                    result.sent_frames += count
                    result.sent_bytes += count * len(frame)
                remaining -= count
    except (OSError, asyncio.TimeoutError, asyncio.IncompleteReadError, ValueError) as error:
        result.error = "{}: {}: {}".format(phase, type(error).__name__, error)
        return False
    return True


async def benchmark(args):
    frame = make_frame(args.payload_size, args.format)
    results = [ConnectionResult() for _ in range(args.connections)]
    opened_sessions = []
    try:
        connect_start = time.perf_counter_ns()
        sessions = await asyncio.gather(*(
            open_client(args, result, opened_sessions) for result in results
        ))
        connect_seconds = (time.perf_counter_ns() - connect_start) / 1_000_000_000
        indices = [index for index, session in enumerate(sessions) if session is not None]
        warmed = await asyncio.gather(*(
            exercise(args, sessions[index], results[index], frame, args.warmup, False)
            for index in indices
        ))
        for index, ready in zip(indices, warmed):
            results[index].ready = ready
        active = [index for index in indices if results[index].ready]
        start = time.perf_counter_ns()
        await asyncio.gather(*(
            exercise(args, sessions[index], results[index], frame, args.messages, True)
            for index in active
        ))
        seconds = (time.perf_counter_ns() - start) / 1_000_000_000
    finally:
        await asyncio.gather(*(
            close_writer(session[1]) for session in opened_sessions
        ))

    sent_frames = sum(result.sent_frames for result in results)
    sent_bytes = sum(result.sent_bytes for result in results)
    received_frames = sum(result.received_frames for result in results)
    received_bytes = sum(result.received_bytes for result in results)
    completed = sum(
        result.ready and not result.error and
        (result.received_frames if args.mode == "echo" else result.sent_frames) == args.messages
        for result in results
    )
    errors = Counter(result.error for result in results if result.error)
    return {
        "target": "{}:{}".format(args.host, args.port),
        "mode": args.mode,
        "format": args.format,
        "payload_bytes": args.payload_size,
        "frame_bytes": len(frame),
        "requested_connections": args.connections,
        "connected": sum(result.connected for result in results),
        "active_connections": len(active),
        "completed_connections": completed,
        "failed_connections": len(results) - completed,
        "messages_per_connection": args.messages,
        "warmup_per_connection": args.warmup,
        "connect_seconds": connect_seconds,
        "connect_latency_ms": latency_summary([result.connect_ms for result in results if result.connected]),
        "measure_seconds": seconds,
        "sent_frames": sent_frames,
        "sent_bytes": sent_bytes,
        "client_send_frames_per_second": sent_frames / seconds if seconds else 0.0,
        "client_send_mib_per_second": sent_bytes / seconds / (1024 * 1024) if seconds else 0.0,
        "verified_responses": received_frames,
        "received_bytes": received_bytes,
        "response_frames_per_second": received_frames / seconds if seconds else 0.0,
        "rtt_ms": latency_summary([sample for result in results for sample in result.rtt_ms]),
        "errors": dict(errors),
        "note": (
            "send 仅表示客户端 write/drain 完成，不证明服务端收到、分帧或处理完成；不提供业务 RTT。"
            if args.mode == "send" else
            "echo 校验完整原样响应，每连接仅一个在途请求；RTT 包含客户端、网络及服务端时间。"
        ),
    }


def print_latency(label, summary):
    if summary is None:
        print("{}: N/A".format(label))
        return
    print("{}: mean={:.3f} p50={:.3f} p95={:.3f} p99={:.3f} max={:.3f} ms (n={})".format(
        label, summary["mean"], summary["p50"], summary["p95"], summary["p99"],
        summary["max"], summary["samples"]
    ))


def print_report(report):
    print("目标: {}  mode={}  format={}".format(report["target"], report["mode"], report["format"]))
    print("连接: requested={} connected={} completed={} failed={}".format(
        report["requested_connections"], report["connected"], report["completed_connections"],
        report["failed_connections"]
    ))
    print_latency("连接耗时", report["connect_latency_ms"])
    print("测量: {:.3f} s；每帧 {} B；预热不计入结果".format(report["measure_seconds"], report["frame_bytes"]))
    print("客户端发送: {} 帧 / {} B，{:.1f} 帧/s，{:.3f} MiB/s".format(
        report["sent_frames"], report["sent_bytes"], report["client_send_frames_per_second"],
        report["client_send_mib_per_second"]
    ))
    if report["mode"] == "echo":
        print("完整响应: {} 帧，{:.1f} 帧/s".format(
            report["verified_responses"], report["response_frames_per_second"]
        ))
    print_latency("请求 RTT", report["rtt_ms"])
    for error, count in report["errors"].items():
        print("错误 x{}: {}".format(count, error))
    print(report["note"])


def main(argv=None):
    args = parse_args(argv)
    try:
        report = asyncio.run(benchmark(args))
    except KeyboardInterrupt:
        print("压测已中断", file=sys.stderr)
        return 130
    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    else:
        print_report(report)
    return 1 if report["failed_connections"] else 0


if __name__ == "__main__":
    sys.exit(main())
