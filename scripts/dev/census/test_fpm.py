"""Verify ordinary PHP-FPM requests leave private Census state untouched."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time


HEADER = struct.Struct("!BBHHBB")
BEGIN_REQUEST, END_REQUEST, PARAMS, STDIN, STDOUT, STDERR = 1, 3, 4, 5, 6, 7


def record(kind, data=b""):
    return HEADER.pack(1, kind, 1, len(data), 0, 0) + data


def encoded_size(size):
    return bytes([size]) if size < 128 else struct.pack("!I", size | 0x80000000)


def request(script):
    parameters = {
        "SCRIPT_FILENAME": str(script),
        "REQUEST_METHOD": "GET",
        "REQUEST_URI": "/workload.php",
        "SERVER_PROTOCOL": "HTTP/1.1",
        "GATEWAY_INTERFACE": "CGI/1.1",
        "REDIRECT_STATUS": "200",
    }
    payload = bytearray()
    for key, value in parameters.items():
        name, value = key.encode(), os.fsencode(value)
        payload.extend(encoded_size(len(name)) + encoded_size(len(value)) + name + value)
    return record(BEGIN_REQUEST, struct.pack("!HB5x", 1, 0)) + record(PARAMS, payload) + record(PARAMS) + record(STDIN)


def read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise RuntimeError("Truncated FastCGI record")
    return data


def read_response(stream):
    stdout = bytearray()
    while True:
        version, kind, identifier, length, padding, _ = HEADER.unpack(read_exact(stream, HEADER.size))
        if version != 1 or identifier != 1:
            raise RuntimeError("Unexpected FastCGI response header")
        body = read_exact(stream, length)
        read_exact(stream, padding)
        if kind == STDOUT:
            stdout.extend(body)
        elif kind == STDERR and body:
            raise RuntimeError("The FastCGI request produced diagnostics")
        elif kind == END_REQUEST:
            if body != bytes(8):
                raise RuntimeError("The FastCGI request failed")
            return bytes(stdout).partition(b"\r\n\r\n")[2]


@contextmanager
def connect(address, process):
    deadline = time.monotonic() + 10
    with socket.socket(socket.AF_UNIX) as peer:
        peer.settimeout(2)
        while True:
            try:
                peer.connect(str(address))
            except (FileNotFoundError, ConnectionRefusedError):
                if process.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("The disposable FPM pool did not start") from None
                time.sleep(0.025)
            else:
                yield peer
                return


def verify(binary):
    with tempfile.TemporaryDirectory(prefix="census-fpm-", dir="/tmp") as directory:
        root = Path(directory).resolve()
        home, state, source = (root / name for name in ("home", "state", "source"))
        for path in (home, state, source):
            path.mkdir()
        script = source / "workload.php"
        workload = b'<?php echo PHP_SAPI, "=", array_sum(range(1, 20));'
        script.write_bytes(workload)
        address, config = root / "fpm.sock", root / "pool.conf"
        config.write_text(f"[global]\nerror_log = {root / 'fpm.log'}\n[www]\nlisten = {address}\nlisten.mode = 0600\n"
                          f"pm = static\npm.max_children = 1\nclear_env = no\nchdir = {source}\n")
        env = {**os.environ, "HOME": str(home), "XDG_STATE_HOME": str(state)}
        process = subprocess.Popen([binary, "-n", "-F", "-y", config], env=env,
                                   stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            payload = request(script)
            for _ in range(40):
                with connect(address, process) as peer, peer.makefile("rb") as stream:
                    peer.sendall(payload)
                    if read_response(stream) != b"fpm-fcgi=210":
                        raise RuntimeError("Unexpected ordinary PHP-FPM response")
            if any(home.iterdir()) or any(state.iterdir()) or list(source.iterdir()) != [script] or script.read_bytes() != workload:
                raise RuntimeError("Ordinary PHP-FPM requests created state or changed the source tree")
        finally:
            if process.poll() is None:
                process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    print("40 ordinary FastCGI requests passed without Census state")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("php_fpm", type=Path)
    arguments = parser.parse_args()
    if os.geteuid() == 0:
        parser.error("Run the FPM probe as an unprivileged user")
    verify(arguments.php_fpm.resolve(strict=True))
