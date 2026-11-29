"""Test the native Census upload workflow against a disposable local receiver."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import closing, contextmanager
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
import unittest

from receiver import PROTOCOL, Receiver, deduplication_id
from server import ACCEPTED, SOCKET_NAME, handle, listen


class TransportTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.rules = json.loads(subprocess.check_output([PHP, "--census", "--build-rules"]))

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="census-", dir="/tmp")
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name).resolve()
        self.home = self.directory / "home"
        self.home.mkdir()
        state_base = "Library/Application Support" if sys.platform == "darwin" else ".local/state"
        self.state = self.home / state_base / "php-census"
        self.state.parent.mkdir(parents=True)
        self.source = self.directory / "source"
        self.source.mkdir()
        self.file = self.source / "sample.php"
        self.file.write_text("<?php $value = (int) 1;")
        self.env = {**os.environ, "HOME": str(self.home), "XDG_STATE_HOME": ""}
        self.receiver = Receiver(self.state, self.rules)
        self.requests = 0

    @contextmanager
    def serving(self, on_reply=None):
        stopped = threading.Event()
        errors = []

        class Connection:
            def __init__(self, peer):
                self.peer = peer

            def __getattr__(self, name):
                return getattr(self.peer, name)

            def sendall(self, response):
                if on_reply is None or on_reply(response):
                    self.peer.sendall(response)

        with listen(self.receiver) as listener:
            def serve():
                try:
                    while not stopped.is_set():
                        try:
                            peer, _ = listener.accept()
                        except TimeoutError:
                            continue
                        with peer:
                            self.requests += 1
                            handle(self.receiver, Connection(peer))
                except Exception as error:
                    errors.append(error)

            worker = threading.Thread(target=serve, daemon=True)
            worker.start()
            try:
                yield
            finally:
                stopped.set()
                worker.join(timeout=6)
                self.assertFalse(worker.is_alive())
                if errors:
                    raise errors[0]

    def php(self, *args):
        return subprocess.run([PHP, "--census", *args, self.source], check=True, capture_output=True,
                              env=self.env, timeout=20)

    def status(self):
        return json.loads(self.php("status").stdout)

    def target_state(self):
        [target] = (entry for entry in self.state.iterdir() if entry.is_dir())
        return target

    def accepted(self):
        with closing(sqlite3.connect(self.receiver.database_path)) as database:
            return database.execute("SELECT dedup_id, period, receipt, report FROM accepted").fetchall()

    def test_default_local_and_off_never_open_the_receiver_socket(self):
        with self.serving():
            self.assertEqual(self.php().stderr, b"")
            self.assertIsNotNone(self.status()["last_local_period"])
            self.assertTrue(self.status()["upload_available"])
            self.php("off")
            self.php()
            self.assertEqual(self.status()["mode"], "off")
        self.assertEqual(self.requests, 0)
        self.assertEqual(self.accepted(), [])

    def test_cached_receipt_skips_scan_and_network(self):
        with self.serving():
            self.php()
            # A later opt-in scans freshly rather than uploading an earlier local snapshot.
            self.file.write_text("<?php $value = (bool) 1;")
            self.assertEqual(self.php("on").stderr, b"")
            [(dedup_id, period, receipt, serialized)] = self.accepted()
            self.assertEqual(json.loads(serialized)["application"]["syntax"]["(bool)"], "1")
            target = self.target_state()
            [snapshot] = target.glob("snapshot-*.json")
            self.assertEqual(json.loads(snapshot.read_bytes()), json.loads(serialized))
            self.assertEqual(deduplication_id((target / "token").read_bytes()), dedup_id)
            self.assertEqual((target / "receipt").read_text(), period + receipt)
            self.assertEqual((target / "receipt").stat().st_mode & 0o777, 0o600)

            self.file.unlink()
            self.source.rmdir()
            before = self.requests
            self.assertEqual(self.php().stderr, b"")
            self.assertEqual(self.php("on").stderr, b"")
            self.assertEqual(self.status()["last_accepted_period"], period)
            self.assertGreater(self.status()["next_due_period"], period)
            self.assertEqual(self.requests, before)

        self.assertEqual(self.php().stderr, b"")
        self.assertEqual(self.status()["last_accepted_period"], period)
        self.assertFalse(self.status()["upload_available"])
        self.assertEqual(self.requests, 2)

    def test_standalone_receiver_command_accepts_and_stops_cleanly(self):
        script = Path(__file__).with_name("server.py")
        command = [sys.executable, "-B", script, "--php", PHP, "--php", SECOND_PHP,
                   "--state-directory", self.state]
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=self.env) as process:
            try:
                deadline = time.monotonic() + 5
                while not self.status()["upload_available"] and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(self.status()["upload_available"])
                self.assertEqual(self.php("on").stderr, b"")
                alternate_source = self.directory / "alternate"
                alternate_source.mkdir()
                (alternate_source / "sample.php").write_text("<?php $value = (bool) 1;")
                result = subprocess.run([SECOND_PHP, "--census", "on", alternate_source], check=True,
                                        capture_output=True, env=self.env, timeout=20)
                self.assertEqual(result.stderr, b"")
                syntax = [json.loads(report)["application"]["syntax"] for _, _, _, report in self.accepted()]
                self.assertCountEqual([(section["(int)"], section["(bool)"]) for section in syntax],
                                      [("1", "0"), ("0", "1")])
            finally:
                if process.poll() is None:
                    process.terminate()
                try:
                    stdout, stderr = process.communicate(timeout=6)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.communicate()
                    raise
        self.assertEqual((process.returncode, stdout, stderr), (0, b"", b""))
        self.assertFalse((self.state / SOCKET_NAME).exists())

    def test_survives_receiver_unavailability_and_rejects_an_unsafe_socket(self):
        self.assertIn(b"submission is unavailable", self.php("on").stderr)
        with self.serving():
            (self.state / SOCKET_NAME).chmod(0o666)
            self.assertIn(b"submission is unavailable", self.php().stderr)
            self.assertFalse(self.status()["upload_available"])
            (self.state / SOCKET_NAME).chmod(0o600)
            self.assertEqual(self.php().stderr, b"")
        self.assertEqual(len(self.accepted()), 1)
        self.assertEqual(self.requests, 2)

    def test_lost_response_recovers_receipt_via_preflight(self):
        def drop_acceptances(response):
            return response[0] != ACCEPTED

        with self.serving(drop_acceptances):
            self.assertIn(b"submission is unavailable", self.php("on").stderr)
            self.assertIsNone(self.status()["last_accepted_period"])
            self.assertEqual(len(self.accepted()), 1)
            self.assertEqual(self.requests, 3)

        self.file.unlink()
        self.source.rmdir()
        self.receiver = Receiver(self.state, self.rules)
        with self.serving():
            self.assertEqual(self.php().stderr, b"")
        self.assertEqual(self.requests, 4)
        self.assertEqual(len(self.accepted()), 1)
        self.assertEqual(self.status()["last_accepted_period"], self.accepted()[0][1])

    def test_lease_contention_returns_before_opening_source(self):
        self.php()
        token = (self.target_state() / "token").read_bytes()
        lease = self.receiver.preflight(PROTOCOL, token, deduplication_id(token))
        self.assertEqual(lease["status"], "lease")
        self.file.unlink()
        self.source.rmdir()
        with self.serving():
            self.assertEqual(self.php("on").stderr, b"")
        self.assertEqual(self.requests, 1)
        self.assertEqual(self.accepted(), [])

    def test_unresponsive_receiver_has_a_bounded_deadline(self):
        # Keep the socket discoverable and leave both requests unanswered.
        with listen(self.receiver):
            started = time.monotonic()
            result = self.php("on")
            self.assertLess(time.monotonic() - started, 7)
        self.assertIn(b"submission is unavailable", result.stderr)
        self.assertEqual(self.accepted(), [])
        self.assertIsNone(self.status()["last_accepted_period"])

    def test_revocation_during_scan_cancels_submission(self):
        # An intentional parse workload gives off time to persist its decision while the target lock is free.
        source = "<?php " + "strlen('fixed sample');\n" * 300
        for i in range(600):
            (self.source / f"source-{i}.php").write_text(source)
        leased = threading.Event()
        release = threading.Event()

        def hold_lease(response):
            if response[0] == 1:
                leased.set()
                return release.wait(timeout=1.5)
            return True

        with self.serving(hold_lease), ThreadPoolExecutor(max_workers=2) as pool:
            upload = pool.submit(self.php, "on")
            self.assertTrue(leased.wait(timeout=5))
            revoke = pool.submit(self.php, "off")
            # Let off reach the target lock before releasing preflight.
            threading.Event().wait(0.1)
            release.set()
            self.assertEqual(revoke.result().stderr, b"")
            self.assertEqual(upload.result().stderr, b"")
        self.assertEqual(self.status()["mode"], "off")
        self.assertEqual(self.requests, 1)
        self.assertEqual(self.accepted(), [])


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        raise SystemExit("Usage: python3 -B test_transport.py /absolute/path/to/php [second-php]")
    PHP = Path(sys.argv.pop(1)).resolve(strict=True)
    SECOND_PHP = Path(sys.argv.pop()).resolve(strict=True) if len(sys.argv) == 2 else PHP
    unittest.main(verbosity=2)
