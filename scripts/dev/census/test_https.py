"""Build local TLS fixtures and test Census against a loopback-only receiver."""

import argparse
from contextlib import closing, contextmanager
from datetime import datetime, timezone
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, HTTPServer
import io
import json
import os
from pathlib import Path
import socket
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from urllib.parse import urlsplit

from contract import InvalidReport
from receiver import InvalidRequest, Receiver, deduplication_id
from server import ACCEPTED, PREFLIGHT, REPLY_BYTES, REQUEST_HEADER_BYTES, SUBMIT_PREFIX_BYTES, process_frame


CONTENT_TYPE = "application/octet-stream"


def prepare(directory):
    directory.mkdir(mode=0o700, parents=True, exist_ok=False)

    def openssl(*arguments):
        subprocess.run(["openssl", *arguments], cwd=directory, check=True, capture_output=True)

    openssl("req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=Census Test CA",
            "-addext", "basicConstraints=critical,CA:TRUE", "-addext", "keyUsage=critical,keyCertSign,cRLSign",
            "-addext", "subjectKeyIdentifier=hash", "-keyout", "ca.key", "-out", "ca.pem")
    for name, identity in (("trusted", "IP:127.0.0.1"), ("wrong-host", "IP:127.0.0.2"),
                           ("upstream", "DNS:census-receiver.test")):
        request = f"{name}.csr"
        extensions = directory / f"{name}.ext"
        extensions.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature,keyEncipherment\n"
                              "extendedKeyUsage=serverAuth\nsubjectKeyIdentifier=hash\nauthorityKeyIdentifier=keyid:always\n"
                              f"subjectAltName={identity}\n")
        openssl("req", "-new", "-newkey", "rsa:2048", "-nodes", "-subj", "/CN=Census Test Server",
                "-keyout", f"{name}.key", "-out", request)
        openssl("x509", "-req", "-days", "2", "-in", request, "-CA", "ca.pem", "-CAkey", "ca.key",
                "-CAcreateserial", "-extfile", extensions.name, "-out", f"{name}.pem")
    openssl("req", "-new", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=Untrusted Census Test",
            "-addext", "subjectAltName=IP:127.0.0.1", "-keyout", "untrusted.key", "-out", "untrusted.pem")


class LoopbackReceiver(HTTPServer):
    def get_request(self):
        peer, address = super().get_request()
        peer.settimeout(3)
        try:
            return self.tls.wrap_socket(peer, server_side=True), address
        except OSError:
            peer.close()
            raise

    def handle_error(self, request, address):
        if not isinstance(sys.exc_info()[1], (ConnectionError, ssl.SSLError)):
            super().handle_error(request, address)


class HttpsTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="census-https-", dir="/tmp")
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name).resolve()
        self.home = self.directory / "home"
        self.home.mkdir()
        self.source = self.directory / "source"
        self.source.mkdir()
        (self.source / "fixture.php").write_text("<?php $value = (int) 1;")
        self.env = {**os.environ, "HOME": str(self.home), "XDG_STATE_HOME": ""}
        self.env.pop("SSLKEYLOGFILE", None)
        state_base = "Library/Application Support" if sys.platform == "darwin" else ".local/state"
        self.state = self.home / state_base / "php-census"
        url = json.loads(self.php("status").stdout)["upload_endpoint"]
        self.endpoint = urlsplit(url)
        if (self.endpoint.scheme != "https" or self.endpoint.hostname != "127.0.0.1"
                or not self.endpoint.port or self.endpoint.username or self.endpoint.query or self.endpoint.fragment):
            self.fail("Use a Census binary built with an IPv4 loopback HTTPS endpoint")
        rules = json.loads(subprocess.check_output([PHP, "--census", "--build-rules"]))
        self.receiver = Receiver(self.directory / "receiver", rules)
        self.requests = []

    def php(self, *arguments, binary=None, environment=None):
        return subprocess.run([binary or PHP, "--census", *arguments, self.source], env=environment or self.env,
                              capture_output=True, check=True, timeout=10)

    def accepted(self):
        with closing(sqlite3.connect(self.receiver.database_path)) as database:
            return database.execute("SELECT dedup_id, period, receipt, report FROM accepted").fetchall()

    @contextmanager
    def serving(self, certificate="trusted", redirect=False, oversize=False, drop_receipt=False):
        fixture = self
        path = self.endpoint.path or "/"

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *_arguments):
                pass

            def respond(self, code, body=b"", location=None):
                self.send_response(code)
                self.send_header("Content-Type", CONTENT_TYPE)
                self.send_header("Content-Length", str(len(body)))
                if location:
                    self.send_header("Location", location)
                self.end_headers()
                try:
                    self.wfile.write(body)
                except OSError:
                    pass

            def do_GET(self):
                fixture.requests.append(("GET", self.path))
                self.respond(400)

            def do_POST(self):
                fixture.requests.append(("POST", self.path))
                length = self.headers.get("Content-Length", "")
                if self.path != path or self.headers.get("Content-Type") != CONTENT_TYPE or not length.isdecimal():
                    self.respond(400)
                    return
                length = int(length)
                if not REQUEST_HEADER_BYTES <= length <= SUBMIT_PREFIX_BYTES + fixture.receiver.contract.limits["report_bytes"]:
                    self.respond(400)
                    return
                request_body = self.rfile.read(length)
                if len(request_body) != length:
                    self.respond(400)
                    return
                if redirect:
                    self.respond(303, location="/unexpected-redirect")
                    return
                if oversize:
                    self.respond(200, bytes(REPLY_BYTES + 1))
                    return
                frame = io.BytesIO(request_body)

                def read(size):
                    chunk = frame.read(size)
                    if len(chunk) != size:
                        raise EOFError
                    return chunk

                try:
                    response = process_frame(fixture.receiver, read, length)
                except (EOFError, InvalidReport, InvalidRequest, UnicodeError):
                    self.respond(400)
                    return
                if drop_receipt and response[0] == ACCEPTED:
                    return
                self.respond(200, response)

        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(CERTS / f"{certificate}.pem", CERTS / f"{certificate}.key")
        with LoopbackReceiver(("127.0.0.1", self.endpoint.port), Handler) as server:
            server.tls = tls
            worker = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
            worker.start()
            try:
                yield
            finally:
                server.shutdown()
                worker.join(timeout=5)
                self.assertFalse(worker.is_alive())

    def test_default_local_off_and_status_do_not_connect(self):
        with self.serving():
            self.php()
            self.php("status")
            self.php("off")
            self.php()
            self.php("local")
        self.assertFalse(self.requests)
        self.assertFalse(self.accepted())

    def test_endpoint_requires_its_own_consent_and_receipt(self):
        self.php(binary=UNIX_PHP)
        self.php("on", binary=UNIX_PHP)
        [directory] = (entry for entry in self.state.iterdir() if entry.is_dir())
        period = datetime.now(timezone.utc).strftime("%Y-%m")
        local_receipt = directory / "receipt"
        local_receipt.write_text(period + "a" * 64)
        local_receipt.chmod(0o600)
        environment = {**self.env, "https_proxy": "http://127.0.0.1:0", "no_proxy": ""}
        with self.serving():
            self.assertEqual(json.loads(self.php("status").stdout)["mode"], "local")
            self.assertIsNone(json.loads(self.php("status").stdout)["last_accepted_period"])
            self.php()
            self.assertFalse(self.requests)
            self.assertEqual(self.php("on", environment=environment).stderr, b"")
            self.assertEqual(len(self.requests), 2)
            self.php()
            self.assertEqual(len(self.requests), 2)
            self.assertEqual(json.loads(self.php("status", binary=UNIX_PHP).stdout)["mode"], "local")
            self.php("local", binary=UNIX_PHP)
            self.php()
            self.assertEqual(len(self.requests), 2)
        [row] = self.accepted()
        endpoint_id = hashlib.sha256(b"PHP Census upload endpoint v1\0" + self.endpoint.geturl().encode()).hexdigest()
        remote_receipt = directory / f"receipt-{endpoint_id}"
        self.assertEqual(remote_receipt.read_text(), row[1] + row[2])
        self.assertEqual(remote_receipt.stat().st_mode & 0o777, 0o600)
        self.assertEqual(local_receipt.read_text(), period + "a" * 64)

    def test_consent_for_a_different_https_endpoint_is_inactive(self):
        self.php()
        [directory] = (entry for entry in self.state.iterdir() if entry.is_dir())
        foreign_id = hashlib.sha256(b"PHP Census upload endpoint v1\0https://127.0.0.1/other").hexdigest()
        consent = directory / "consent"
        consent.write_text(f"on-{foreign_id}")
        consent.chmod(0o600)
        with self.serving():
            self.assertEqual(json.loads(self.php("status").stdout)["mode"], "local")
            self.php()
            self.assertFalse(self.requests)
            self.php("local")
            self.assertEqual(consent.read_text(), "local")

    def test_tls_handshake_deadline_is_bounded(self):
        with socket.socket() as listener:
            listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            listener.bind(("127.0.0.1", self.endpoint.port))
            listener.listen(4)
            started = time.monotonic()
            self.assertIn(b"submission is unavailable", self.php("on").stderr)
            self.assertLess(time.monotonic() - started, 7)
        self.assertFalse(self.accepted())

    def test_untrusted_certificate_and_wrong_hostname_receive_no_request(self):
        for certificate in ("untrusted", "wrong-host"):
            with self.subTest(certificate=certificate), self.serving(certificate=certificate):
                self.assertIn(b"submission is unavailable", self.php("on").stderr)
                self.assertFalse(self.requests)
                self.assertFalse(self.accepted())

    def test_tls_key_logging_environment_blocks_submission(self):
        keylog = self.directory / "tls-keys"
        with self.serving():
            self.assertIn(b"submission is unavailable", self.php("on", environment={**self.env, "SSLKEYLOGFILE": str(keylog)}).stderr)
        self.assertFalse(self.requests)
        self.assertFalse(keylog.exists())

    def test_redirect_and_oversized_reply_leave_the_target_due(self):
        for response in ("redirect", "oversize"):
            with self.subTest(response=response), self.serving(**{response: True}):
                self.requests.clear()
                self.assertIn(b"submission is unavailable", self.php("on").stderr)
                self.assertEqual(self.requests, [("POST", self.endpoint.path or "/")] * 2)
                self.assertFalse(self.accepted())

    def test_lost_receipt_recovers_the_same_submission(self):
        with self.serving(drop_receipt=True):
            self.assertIn(b"submission is unavailable", self.php("on").stderr)
            [original] = self.accepted()
            self.assertIsNone(json.loads(self.php("status").stdout)["last_accepted_period"])
        with self.serving():
            self.assertEqual(self.php().stderr, b"")
            self.assertEqual(self.accepted(), [original])
            self.assertEqual(json.loads(self.php("status").stdout)["last_accepted_period"], original[1])

    def test_extra_bytes_do_not_create_a_preflight_lease(self):
        token = bytes(range(32))
        request = bytes([1, PREFLIGHT]) + token + deduplication_id(token).encode()
        context = ssl.create_default_context(cafile=CERTS / "ca.pem")
        connection = http.client.HTTPSConnection("127.0.0.1", self.endpoint.port, timeout=3, context=context)
        with self.serving(), closing(connection) as client:
            client.request("POST", self.endpoint.path or "/", body=request + b"X", headers={"Content-Type": CONTENT_TYPE})
            with client.getresponse() as response:
                self.assertEqual(response.status, 400)
        with closing(sqlite3.connect(self.receiver.database_path)) as database:
            self.assertEqual(database.execute("SELECT COUNT(*) FROM leases").fetchone(), (0,))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    setup = actions.add_parser("prepare", help="Create a disposable CA and server certificates")
    setup.add_argument("directory", type=Path)
    test = actions.add_parser("test", help="Exercise a loopback HTTPS build and compare the default Unix build")
    test.add_argument("php", type=Path)
    test.add_argument("unix_php", type=Path)
    test.add_argument("directory", type=Path)
    arguments = parser.parse_args()
    if arguments.action == "prepare":
        prepare(arguments.directory.resolve())
    else:
        PHP = arguments.php.resolve(strict=True)
        UNIX_PHP = arguments.unix_php.resolve(strict=True)
        CERTS = arguments.directory.resolve(strict=True)
        unittest.main(argv=[sys.argv[0]], verbosity=2)
