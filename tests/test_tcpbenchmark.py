import asyncio
import contextlib
import importlib.util
import io
from pathlib import Path
import struct
import sys
import unittest


MODULE_PATH = Path(__file__).resolve().parents[1] / "py" / "tcpbenchmark.py"
SPEC = importlib.util.spec_from_file_location("myco_tcpbenchmark", MODULE_PATH)
bench = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = bench
SPEC.loader.exec_module(bench)


class TcpBenchmarkUnitTests(unittest.TestCase):
    def test_packet_and_raw_encoding(self):
        raw = bench.make_frame(258, "raw")
        packet = bench.make_frame(258, "packet")
        self.assertEqual(len(raw), 258)
        self.assertEqual(raw[:3], b"\x00\x01\x02")
        self.assertEqual(struct.unpack("!8i", packet[:32]), (0, 0, 0, 258, 0, 0, 0, 0))
        self.assertEqual(packet[32:], raw)

    def test_percentiles_and_no_samples(self):
        self.assertIsNone(bench.latency_summary([]))
        result = bench.latency_summary([4.0, 1.0, 3.0, 2.0])
        self.assertEqual(result["samples"], 4)
        self.assertEqual(result["mean"], 2.5)
        self.assertEqual(result["p50"], 2.0)
        self.assertEqual(result["p95"], 4.0)
        self.assertEqual(result["p99"], 4.0)

    def test_invalid_options(self):
        invalid = (
            ["--connections", "0"], ["--messages", "-1"], ["--warmup", "-1"],
            ["--port", "65536"], ["--timeout", "nan"], ["--timeout", "0"],
            ["--payload-size", "5000000"], ["--batch-size", "1000000"],
        )
        for argv in invalid:
            with self.subTest(argv=argv), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    bench.parse_args(argv)


class TcpBenchmarkNetworkTests(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.servers = []
        self.handlers = set()

    async def asyncTearDown(self):
        for server in self.servers:
            server.close()
            await server.wait_closed()
        if self.handlers:
            await asyncio.wait_for(asyncio.gather(*list(self.handlers)), timeout=2.0)

    async def start_server(self, body):
        async def handle(reader, writer):
            task = asyncio.current_task()
            self.handlers.add(task)
            try:
                await body(reader, writer)
            except OSError:
                pass
            finally:
                await bench.close_writer(writer)
                self.handlers.discard(task)

        server = await asyncio.start_server(handle, "127.0.0.1", 0)
        self.servers.append(server)
        return server.sockets[0].getsockname()[1]

    def arguments(self, port, *extra):
        return bench.parse_args([
            "--port", str(port), "--connections", "3", "--messages", "5",
            "--warmup", "2", "--payload-size", "258", "--timeout", "0.5",
            *extra,
        ])

    async def test_echo_handles_fragmented_binary_responses_and_excludes_warmup(self):
        async def echo(reader, writer):
            while True:
                data = await reader.read(17)
                if not data:
                    return
                writer.write(data)
                await writer.drain()

        port = await self.start_server(echo)
        report = await bench.benchmark(self.arguments(port, "--mode", "echo"))
        self.assertEqual(report["connected"], 3)
        self.assertEqual(report["failed_connections"], 0)
        self.assertEqual(report["sent_frames"], 15)
        self.assertEqual(report["verified_responses"], 15)
        self.assertEqual(report["sent_bytes"], 15 * 290)
        self.assertEqual(report["received_bytes"], 15 * 290)
        self.assertEqual(report["rtt_ms"]["samples"], 15)

    async def test_send_does_not_claim_responses_or_rtt(self):
        async def sink(reader, writer):
            while await reader.read(4096):
                pass

        port = await self.start_server(sink)
        report = await bench.benchmark(self.arguments(port, "--mode", "send", "--batch-size", "2"))
        self.assertEqual(report["failed_connections"], 0)
        self.assertEqual(report["sent_frames"], 15)
        self.assertEqual(report["sent_bytes"], 15 * 290)
        self.assertEqual(report["verified_responses"], 0)
        self.assertEqual(report["response_frames_per_second"], 0)
        self.assertIsNone(report["rtt_ms"])
        self.assertIn("不证明服务端", report["note"])

    async def test_echo_timeout_reports_failure_without_success_samples(self):
        async def sink(reader, writer):
            while await reader.read(4096):
                pass

        port = await self.start_server(sink)
        args = self.arguments(port, "--mode", "echo", "--warmup", "0", "--timeout", "0.03")
        report = await bench.benchmark(args)
        self.assertEqual(report["failed_connections"], 3)
        self.assertEqual(report["sent_frames"], 3)
        self.assertEqual(report["verified_responses"], 0)
        self.assertIsNone(report["rtt_ms"])
        self.assertTrue(all("TimeoutError" in error for error in report["errors"]))

    async def test_truncated_response_is_not_counted_as_complete(self):
        async def truncate(reader, writer):
            await reader.read(4096)
            writer.write(b"x")
            await writer.drain()

        port = await self.start_server(truncate)
        report = await bench.benchmark(self.arguments(port, "--mode", "echo", "--warmup", "0"))
        self.assertEqual(report["failed_connections"], 3)
        self.assertEqual(report["verified_responses"], 0)
        self.assertIsNone(report["rtt_ms"])
        self.assertTrue(all("IncompleteReadError" in error for error in report["errors"]))

    async def test_corrupt_echo_is_rejected(self):
        async def corrupt(reader, writer):
            data = await reader.readexactly(290)
            writer.write(bytes([data[0] ^ 1]) + data[1:])
            await writer.drain()

        port = await self.start_server(corrupt)
        report = await bench.benchmark(self.arguments(port, "--mode", "echo", "--warmup", "0"))
        self.assertEqual(report["failed_connections"], 3)
        self.assertEqual(report["verified_responses"], 0)
        self.assertTrue(all("ValueError" in error for error in report["errors"]))

    async def test_warmup_failure_excludes_connection_from_measurement(self):
        async def disconnect(reader, writer):
            await reader.read(4096)

        port = await self.start_server(disconnect)
        report = await bench.benchmark(self.arguments(port, "--mode", "echo"))
        self.assertEqual(report["connected"], 3)
        self.assertEqual(report["active_connections"], 0)
        self.assertEqual(report["sent_frames"], 0)
        self.assertEqual(report["verified_responses"], 0)
        self.assertTrue(all(error.startswith("warmup:") for error in report["errors"]))


if __name__ == "__main__":
    unittest.main()
