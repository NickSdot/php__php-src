"""Exercise the loopback Nginx reference gateway with disposable TLS and Census state."""

import argparse
from contextlib import ExitStack, closing, contextmanager
import http.client
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import shutil
import socket
from socketserver import ThreadingMixIn
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from urllib.parse import urlsplit

from test_https import LoopbackReceiver, prepare


GATEWAY_PORT = 37419
UPSTREAM_PORT = 37420
MEDIA_TYPE = "application/octet-stream"
UPSTREAM_NAME = "census-receiver.test"


class ConcurrentProbe(ThreadingMixIn, LoopbackReceiver):
    daemon_threads = True


class GatewayTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        fixture = tempfile.TemporaryDirectory(prefix="census-gateway-certs-", dir="/tmp")
        cls.addClassCleanup(fixture.cleanup)
        cls.upstream = Path(fixture.name) / "upstream"
        prepare(cls.upstream)
        cls.client_tls = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        cls.client_tls.load_verify_locations(CERTIFICATES / "ca.pem")
        cls.upstream_client_tls = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        cls.upstream_client_tls.load_verify_locations(cls.upstream / "ca.pem")

    def setUp(self):
        fixture = tempfile.TemporaryDirectory(prefix="census-gateway-", dir="/tmp")
        self.addCleanup(fixture.cleanup)
        self.directory = Path(fixture.name).resolve()
        self.home, self.source, self.state = (self.directory / name for name in ("home", "source", "state"))
        self.home.mkdir()
        self.source.mkdir()
        (self.source / "gateway-source-canary.php").write_text("<?php strlen('gateway-literal-canary');")
        self.env = {**os.environ, "HOME": str(self.home), "XDG_STATE_HOME": ""}
        self.env.pop("SSLKEYLOGFILE", None)
        endpoint = urlsplit(json.loads(self.php("status").stdout)["upload_endpoint"])
        self.assertEqual(endpoint.geturl(), f"https://127.0.0.1:{GATEWAY_PORT}/census")
        self.prefix = self.directory / "gateway"
        tls = self.prefix / "tls"
        tls.mkdir(parents=True)
        for source, target in ((CERTIFICATES / "trusted.pem", "edge.pem"), (CERTIFICATES / "trusted.key", "edge.key"),
                               (self.upstream / "ca.pem", "upstream-ca.pem")):
            shutil.copy2(source, tls / target)

    def php(self, *arguments):
        return subprocess.run([PHP, "--census", *arguments, self.source], env=self.env, capture_output=True,
                              check=True, timeout=10)

    @staticmethod
    def connect(port, tls, name):
        peer = socket.create_connection(("127.0.0.1", port), timeout=2)
        try:
            return tls.wrap_socket(peer, server_hostname=name)
        except OSError:
            peer.close()
            raise

    @contextmanager
    def operating(self, command, port, tls, name):
        with subprocess.Popen(command, env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
            try:
                deadline = time.monotonic() + 5
                while True:
                    try:
                        with self.connect(port, tls, name):
                            break
                    except (ConnectionRefusedError, ConnectionResetError):
                        if process.poll() is not None or time.monotonic() >= deadline:
                            self.fail("A loopback service failed to start")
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
                self.assertEqual(stdout, b"")
                self.assertEqual(stderr, b"")
            self.assertIn(process.returncode, (0, -15))

    def receiver(self):
        command = [sys.executable, "-B", Path(__file__).with_name("https_server.py"), "--php", PHP,
                   "--state-directory", self.state, "--port", str(UPSTREAM_PORT), "--certificate",
                   self.upstream / "upstream.pem", "--key", self.upstream / "upstream.key"]
        return self.operating(command, UPSTREAM_PORT, self.upstream_client_tls, UPSTREAM_NAME)

    def gateway(self, upstream_name=UPSTREAM_NAME):
        config = Path(__file__).with_name("nginx.conf").read_text()
        config = config.replace(f"proxy_ssl_name {UPSTREAM_NAME};", f"proxy_ssl_name {upstream_name};")
        configuration = self.prefix / "nginx.conf"
        configuration.write_text(config)
        command = [NGINX, "-p", str(self.prefix) + "/", "-c", configuration, "-e", "stderr", "-g", "daemon off;"]
        return self.operating(command, GATEWAY_PORT, self.client_tls, "127.0.0.1")

    @contextmanager
    def probe(self, received):
        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_arguments):
                pass

            def do_POST(self):
                pending = int(self.headers["Content-Length"])
                first = self.rfile.read(1)
                if not first:
                    return
                received(dict((key.lower(), value) for key, value in self.headers.items()))
                try:
                    if len(self.rfile.read(pending - 1)) != pending - 1:
                        return
                    self.send_response(200)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                except OSError:
                    pass

        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.minimum_version = ssl.TLSVersion.TLSv1_2
        context.load_cert_chain(self.upstream / "upstream.pem", self.upstream / "upstream.key")
        with ConcurrentProbe(("127.0.0.1", UPSTREAM_PORT), Handler) as server:
            server.tls = context
            worker = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
            worker.start()
            try:
                yield
            finally:
                server.shutdown()
                worker.join(timeout=5)
                self.assertFalse(worker.is_alive())

    def request(self, method="POST", path="/census", body=None, headers=None):
        with closing(http.client.HTTPSConnection("127.0.0.1", GATEWAY_PORT, timeout=3, context=self.client_tls)) as client:
            client.request(method, path, body=body, headers=headers or {})
            with client.getresponse() as response:
                result = response.status, response.read()
                self.assertEqual(response.getheader("Cache-Control"), "no-store")
                if response.status == 405:
                    self.assertEqual(response.getheader("Allow"), "POST")
                return result

    def accepted(self):
        with closing(sqlite3.connect(self.state / "receiver.sqlite3")) as database:
            return database.execute("SELECT dedup_id, period, receipt, report FROM accepted").fetchall()

    def test_native_submission_and_receipt_recovery_after_gateway_restart(self):
        with self.receiver(), self.gateway():
            self.assertEqual(self.php("on").stderr, b"")
            [accepted] = self.accepted()
        [receipt] = self.home.rglob("receipt-*")
        receipt.unlink()
        with self.receiver(), self.gateway():
            self.assertEqual(self.php().stderr, b"")
            self.assertEqual(receipt.read_text(), accepted[1] + accepted[2])
        self.assertEqual(self.accepted(), [accepted])
        [token] = self.home.rglob("token")
        stored = (self.state / "receiver.sqlite3").read_bytes()
        for private in (b"gateway-source-canary", b"gateway-literal-canary", b"127.0.0.1", token.read_bytes()):
            self.assertNotIn(private, stored)

    def test_edge_rejects_ambiguous_routes_and_overlarge_frames(self):
        with self.receiver(), self.gateway():
            for route in ("/census?credential=gateway-query-canary", "/%63ensus"):
                status, body = self.request("POST", route, body=b"census")
                self.assertEqual(status, 404)
                self.assertNotIn(b"gateway-query-canary", body)
            self.assertEqual(self.request("GET")[0], 405)
            self.assertEqual(self.request(headers={"Content-Length": "4194471"})[0], 413)
            self.assertEqual(self.request(body=iter([b"census"]), headers={"Transfer-Encoding": "chunked"})[0], 400)
        self.assertFalse(self.accepted())

    def test_gateway_validates_upstream_identity(self):
        with self.receiver():
            with self.gateway(upstream_name="unmatched.test"):
                self.assertIn(b"submission is unavailable", self.php("on").stderr)
            shutil.copy2(CERTIFICATES / "ca.pem", self.prefix / "tls/upstream-ca.pem")
            with self.gateway():
                self.assertIn(b"submission is unavailable", self.php("on").stderr)
        self.assertFalse(self.accepted())

    def test_gateway_streams_and_filters_headers_with_bounded_inflight_work(self):
        arrival = threading.Condition()
        headers = []

        def received(fields):
            with arrival:
                headers.append(fields)
                arrival.notify_all()

        with self.probe(received), self.gateway(), ExitStack() as opened:
            for index in range(4):
                peer = opened.enter_context(self.connect(GATEWAY_PORT, self.client_tls, "127.0.0.1"))
                peer.sendall(b"POST /census HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 8192\r\n"
                             b"Content-Type: application/octet-stream\r\nX-Forwarded-For: 192.0.2.123\r\n"
                             b"Authorization: Bearer gateway-header-canary\r\n\r\n" + b"x" * 2048)
                with arrival:
                    self.assertTrue(arrival.wait_for(lambda: len(headers) > index, timeout=2))
            self.assertEqual(self.request(body=b"census", headers={"Content-Type": MEDIA_TYPE})[0], 503)
            self.assertFalse(list((self.prefix / "client-body").iterdir()))
        self.assertEqual(len(headers), 4)
        for fields in headers:
            self.assertEqual(fields, {"host": UPSTREAM_NAME, "content-length": "8192",
                                      "content-type": MEDIA_TYPE, "connection": "close"})

    def test_gateway_limits_request_rate_with_one_service_key(self):
        with self.probe(lambda _: None), self.gateway():
            with closing(http.client.HTTPSConnection("127.0.0.1", GATEWAY_PORT, timeout=3, context=self.client_tls)) as client:
                replies = []
                for index in range(20):
                    client.request("POST", "/census", body=b"census",
                                   headers={"Content-Type": MEDIA_TYPE, "X-Forwarded-For": f"192.0.2.{index + 1}"})
                    with client.getresponse() as response:
                        replies.append(response.status)
                        response.read()
            self.assertIn(200, replies)
            self.assertIn(429, replies)
            self.assertTrue(all(status in (200, 429) for status in replies))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("nginx", type=Path)
    parser.add_argument("php", type=Path)
    parser.add_argument("certificates", type=Path)
    arguments = parser.parse_args()
    NGINX = arguments.nginx.resolve(strict=True)
    PHP = arguments.php.resolve(strict=True)
    CERTIFICATES = arguments.certificates.resolve(strict=True)
    unittest.main(argv=[sys.argv[0]], verbosity=2)
