"""Serve the reference Census receiver on a private Unix domain socket."""

import argparse
from contextlib import contextmanager
import fcntl
import json
import os
from pathlib import Path
import signal
import socket
import sqlite3
import stat
import subprocess
import threading
import time

from contract import InvalidReport
from receiver import HEX_ID, LEASE_SECONDS, TOKEN_BYTES, InvalidRequest, Receiver, ReceiverUnavailable, authenticate


SOCKET_NAME = "receiver.sock"
PREFLIGHT = 1
SUBMIT = 2
LEASE = 1
ACCEPTED = 2
RETRY = 3
PERIOD_BYTES = 7
ID_BYTES = 64
REPLY_BYTES = 1 + PERIOD_BYTES + ID_BYTES + 1
REQUEST_HEADER_BYTES = 2 + TOKEN_BYTES + ID_BYTES
SUBMIT_PREFIX_BYTES = REQUEST_HEADER_BYTES + ID_BYTES + 4


def read_exact(peer, length, deadline):
    result = bytearray()
    while len(result) < length:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError
        peer.settimeout(remaining)
        chunk = peer.recv(min(length - len(result), 65_536))
        if not chunk:
            raise EOFError
        result.extend(chunk)
    return bytes(result)


def encode_reply(reply):
    period = reply["period"].encode("ascii")
    status = reply["status"]
    if status == "accepted":
        return bytes([ACCEPTED]) + period + reply["receipt"].encode("ascii") + b"\0"
    if status == "lease":
        return bytes([LEASE]) + period + reply["lease"].encode("ascii") + bytes([reply["expires_in"]])
    return bytes([RETRY]) + period + bytes(ID_BYTES) + bytes([min(LEASE_SECONDS, reply["retry_after"])])


def process_frame(receiver, read, frame_length=None):
    """Decode one frame using a reader that returns exactly the requested bytes or raises EOFError."""
    header = read(REQUEST_HEADER_BYTES)
    protocol, operation = header[:2]
    token = header[2:2 + TOKEN_BYTES]
    dedup_id = header[2 + TOKEN_BYTES:].decode("ascii")
    if operation == PREFLIGHT:
        if frame_length is not None and frame_length != REQUEST_HEADER_BYTES:
            raise InvalidRequest("Invalid Census preflight length")
        return encode_reply(receiver.preflight(protocol, token, dedup_id))
    if operation != SUBMIT:
        raise InvalidRequest("Unsupported Census operation")
    authenticate(protocol, token, dedup_id)
    lease = read(ID_BYTES).decode("ascii")
    if not HEX_ID.fullmatch(lease):
        raise InvalidRequest("Invalid Census lease")
    length = int.from_bytes(read(4), "big")
    if (not 0 < length <= receiver.contract.limits["report_bytes"]
            or (frame_length is not None and frame_length != SUBMIT_PREFIX_BYTES + length)):
        raise InvalidReport("Invalid Census report")
    report = read(length)
    return encode_reply(receiver.submit(protocol, token, dedup_id, lease, report))


def handle(receiver, peer):
    deadline = time.monotonic() + 3
    try:
        response = process_frame(receiver, lambda length: read_exact(peer, length, deadline))
    except (EOFError, OSError, UnicodeError, InvalidRequest, InvalidReport, ReceiverUnavailable, sqlite3.Error):
        response = bytes(REPLY_BYTES)
    try:
        peer.settimeout(1)
        peer.sendall(response)
    except OSError:
        pass


@contextmanager
def listen(receiver):
    directory = receiver.database_path.parent
    path = directory / SOCKET_NAME
    lock = os.open(directory / "server.lock", os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600)
    try:
        info = os.fstat(lock)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid() or info.st_mode & 0o077 or info.st_nlink != 1:
            raise PermissionError("Census receiver requires a private server lock")
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            old = path.lstat()
        except FileNotFoundError:
            pass
        else:
            if not stat.S_ISSOCK(old.st_mode) or old.st_uid != os.geteuid():
                raise PermissionError("Census receiver requires a private socket path")
            path.unlink()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as listener:
            listener.bind(str(path))
            bound = path.lstat()
            try:
                path.chmod(0o600)
                listener.settimeout(0.2)
                listener.listen(8)
                yield listener
            finally:
                try:
                    current = path.lstat()
                except FileNotFoundError:
                    pass
                else:
                    if (current.st_dev, current.st_ino) == (bound.st_dev, bound.st_ino):
                        path.unlink()
    finally:
        os.close(lock)


def serve(listener, receiver, stopped):
    while not stopped.is_set():
        try:
            peer, _ = listener.accept()
        except TimeoutError:
            continue
        with peer:
            handle(receiver, peer)


def configured_receiver(directory, binaries):
    rules = [json.loads(subprocess.check_output([path.resolve(strict=True), "--census", "--build-rules"]))
             for path in binaries]
    return Receiver(directory, rules)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--php", type=Path, action="append", required=True,
                        help="Trusted Census CLI build. Repeat for additional builds.")
    parser.add_argument("--state-directory", type=Path, required=True, help="Private Census state directory")
    args = parser.parse_args()

    receiver = configured_receiver(args.state_directory, args.php)
    stopped = threading.Event()

    def stop(_signal, _frame):
        stopped.set()

    signal.signal(signal.SIGINT, stop)
    signal.signal(signal.SIGTERM, stop)
    with listen(receiver) as listener:
        serve(listener, receiver, stopped)


if __name__ == "__main__":
    main()
