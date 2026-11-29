"""Test the Census ASGI ingress and, when given fixtures, its loopback launcher."""

import argparse
import asyncio
from contextlib import closing, contextmanager
import http.client
import json
import os
from pathlib import Path
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from urllib.parse import urlsplit

from https_server import CONTENT_TYPE, CensusHttpsApp
from receiver import deduplication_id
from server import PREFLIGHT, REPLY_BYTES


PHP = CERTIFICATES = None
TOKEN = bytes(range(32))
PREFLIGHT_FRAME = bytes([1, PREFLIGHT]) + TOKEN + deduplication_id(TOKEN).encode("ascii")


class ProbeReceiver:
    contract = SimpleNamespace(limits={"report_bytes": 1024})

    def __init__(self):
        self.calls = 0

    def preflight(self, protocol, token, dedup_id):
        self.calls += 1
        return {"status": "lease", "period": "2026-05", "lease": "a" * 64, "expires_in": 90}


class HttpsIngressTest(unittest.IsolatedAsyncioTestCase):
    def setUp(self):
        self.receiver = ProbeReceiver()
        self.app = CensusHttpsApp(self.receiver, max_inflight=1, body_timeout=0.05)
        self.scope = {"type": "http", "scheme": "https", "method": "POST", "path": "/census", "raw_path": b"/census",
                      "headers": [(b"content-type", CONTENT_TYPE), (b"content-length", str(len(PREFLIGHT_FRAME)).encode())]}

    async def request(self, events=None, receive=None, **changes):
        inputs = iter(events if events is not None else [{"type": "http.request", "body": PREFLIGHT_FRAME}])
        outputs = []

        async def next_input():
            return next(inputs)

        async def send(message):
            outputs.append(message)

        await self.app({**self.scope, **changes}, receive or next_input, send)
        return outputs

    def assert_response(self, outputs, status, size=0):
        head, body = outputs
        self.assertEqual(head["type"], "http.response.start")
        self.assertEqual(head["status"], status)
        self.assertEqual(dict(head["headers"])[b"cache-control"], b"no-store")
        self.assertEqual(dict(head["headers"])[b"content-length"], str(size).encode())
        self.assertEqual(body["type"], "http.response.body")
        self.assertEqual(len(body["body"]), size)

    async def test_route_and_header_rejections_do_not_read_bodies(self):
        headers = self.scope["headers"]
        cases = (
            (400, {"scheme": "http"}),
            (404, {"query_string": b"credential=sentinel"}),
            (404, {"raw_path": b"/%63ensus"}),
            (405, {"method": "GET"}),
            (400, {"headers": headers + [(b"Content-Length", b"98")]}),
            (400, {"headers": headers + [(b"transfer-encoding", b"chunked")]}),
            (400, {"headers": headers + [(b"content-encoding", b"gzip")]}),
            (400, {"headers": [headers[0]]}),
            (415, {"headers": [headers[1]]}),
            (413, {"headers": [headers[0], (b"content-length", b"10000000")]}),
        )
        for status, changes in cases:
            with self.subTest(changes=changes):
                self.assert_response(await self.request(events=[], **changes), status)
        self.assertEqual(self.receiver.calls, 0)

    async def test_only_complete_bounded_frames_reach_admission(self):
        for body in (PREFLIGHT_FRAME[:-1], PREFLIGHT_FRAME + b"X"):
            self.assert_response(await self.request([{"type": "http.request", "body": body}]), 400)
        self.assertEqual(self.receiver.calls, 0)
        self.assert_response(await self.request([
            {"type": "http.request", "body": PREFLIGHT_FRAME[:31], "more_body": True},
            {"type": "http.request", "body": PREFLIGHT_FRAME[31:]},
        ]), 200, REPLY_BYTES)
        self.assertEqual(self.receiver.calls, 1)

    async def test_timeout_and_disconnect_release_ingress_capacity(self):
        async def wait_for_body():
            await asyncio.Event().wait()

        self.assert_response(await self.request(receive=wait_for_body), 408)
        self.assertEqual(await self.request([
            {"type": "http.request", "body": PREFLIGHT_FRAME[:31], "more_body": True},
            {"type": "http.disconnect"},
        ]), [])
        self.assertEqual(self.receiver.calls, 0)
        self.assert_response(await self.request(), 200, REPLY_BYTES)

    async def test_cancelled_request_occupies_capacity_until_worker_finishes(self):
        entered, release = threading.Event(), threading.Event()

        def preflight(*arguments):
            entered.set()
            if not release.wait(timeout=5):
                raise RuntimeError("Test did not release the admission worker")
            return ProbeReceiver.preflight(self.receiver, *arguments)

        self.receiver.preflight = preflight
        job = asyncio.create_task(self.request())
        try:
            self.assertTrue(await asyncio.to_thread(entered.wait, 1))
            job.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await job
            self.assert_response(await self.request(events=[]), 503)
        finally:
            release.set()
        async with asyncio.timeout(2):
            while self.app.active:
                await asyncio.sleep(0.01)
        self.assert_response(await self.request(), 200, REPLY_BYTES)

    async def test_internal_error_returns_an_empty_response(self):
        def preflight(*_arguments):
            raise RuntimeError("private request data")

        self.receiver.preflight = preflight
        self.assert_response(await self.request(), 500)
        self.assertEqual(self.app.active, 0)


class LoopbackLauncherTest(unittest.TestCase):
    def setUp(self):
        if PHP is None:
            self.skipTest("Supply a loopback HTTPS CLI and certificates to test the launcher")
        work = tempfile.TemporaryDirectory(prefix="census-ingress-", dir="/tmp")
        self.addCleanup(work.cleanup)
        self.directory = Path(work.name).resolve()
        self.source, self.home, self.state = (self.directory / name for name in ("source", "home", "receiver"))
        self.source.mkdir()
        self.home.mkdir()
        (self.source / "ingress-private-filename.php").write_text("<?php strlen('ingress-private-literal');")
        self.env = {**os.environ, "HOME": str(self.home), "XDG_STATE_HOME": ""}
        self.env.pop("SSLKEYLOGFILE", None)
        url = json.loads(self.php("status").stdout)["upload_endpoint"]
        self.endpoint = urlsplit(url)
        if (self.endpoint.scheme != "https" or self.endpoint.hostname != "127.0.0.1" or not self.endpoint.port
                or self.endpoint.username or self.endpoint.query or self.endpoint.fragment):
            self.fail("Use a PHP build with a fixed IPv4 loopback endpoint")
        self.path = self.endpoint.path or "/"
        self.context = ssl.create_default_context(cafile=CERTIFICATES / "ca.pem")

    def php(self, *arguments):
        return subprocess.run([PHP, "--census", *arguments, self.source], env=self.env, capture_output=True,
                              check=True, timeout=10)

    def request(self, method, path):
        with closing(http.client.HTTPSConnection("127.0.0.1", self.endpoint.port, timeout=1, context=self.context)) as client:
            client.request(method, path, headers={"x-census-canary": "ingress-private-header"})
            with client.getresponse() as response:
                return response.status, response.read()

    @contextmanager
    def serving(self):
        server = Path(__file__).with_name("https_server.py")
        command = [sys.executable, "-B", server, "--php", PHP, "--state-directory", self.state, "--port", str(self.endpoint.port),
                   "--path", self.path, "--certificate", CERTIFICATES / "trusted.pem", "--key", CERTIFICATES / "trusted.key"]
        with subprocess.Popen(command, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                deadline = time.monotonic() + 5
                while True:
                    try:
                        self.assertEqual(self.request("GET", self.path), (405, b""))
                        break
                    except (ConnectionRefusedError, ConnectionResetError):
                        if process.poll() is not None or time.monotonic() > deadline:
                            self.fail("Loopback HTTPS receiver failed to bind")
                        time.sleep(0.03)
                yield
            finally:
                if process.poll() is None:
                    process.terminate()
                try:
                    stdout, stderr = process.communicate(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.communicate()
                    raise
            self.assertIn(process.returncode, (0, -15))
            self.assertEqual(stdout, b"")
            self.assertEqual(stderr, b"")

    def accepted(self):
        with closing(sqlite3.connect(self.state / "receiver.sqlite3")) as database:
            return database.execute("SELECT dedup_id, period, receipt, report FROM accepted").fetchall()

    def test_native_receipt_survives_restart_and_request_data_stays_out_of_logs(self):
        with self.serving():
            self.assertEqual(self.request("POST", self.path + "?ingress-private-query"), (404, b""))
            self.assertEqual(self.php("on").stderr, b"")
            [original] = self.accepted()
        [receipt] = self.home.rglob("receipt-*")
        [token] = self.home.rglob("token")
        receipt.unlink()
        with self.serving():
            self.assertEqual(self.php().stderr, b"")
        self.assertEqual(self.accepted(), [original])
        self.assertEqual(receipt.read_text(), original[1] + original[2])
        self.assertEqual(original[0], deduplication_id(token.read_bytes()))
        database = (self.state / "receiver.sqlite3").read_bytes()
        for private in (b"ingress-private-", b"127.0.0.1", token.read_bytes()):
            self.assertNotIn(private, database)

    def test_operator_erasure_preserves_the_native_receipt(self):
        with self.serving():
            self.assertEqual(self.php("on").stderr, b"")
            [(dedup_id, period, receipt_id, _)] = self.accepted()
            command = Path(__file__).with_name("retention.py")
            result = subprocess.run([sys.executable, "-B", command, "--state-directory", self.state,
                                     "erase-payloads", "--through-month", period], capture_output=True, check=True, timeout=10)
            self.assertEqual(json.loads(result.stdout), {"through_month": period, "payloads_erased": 1})
            self.assertEqual(result.stderr, b"")
            [receipt] = self.home.rglob("receipt-*")
            receipt.unlink()
            self.assertEqual(self.php().stderr, b"")
            self.assertEqual(receipt.read_text(), period + receipt_id)
        self.assertEqual(self.accepted(), [(dedup_id, period, receipt_id, "")])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--loopback", nargs=2, type=Path, metavar=("HTTPS_PHP", "CERTIFICATES"))
    arguments = parser.parse_args()
    if arguments.loopback:
        PHP, CERTIFICATES = (path.resolve(strict=True) for path in arguments.loopback)
    unittest.main(argv=[sys.argv[0]], verbosity=2)
