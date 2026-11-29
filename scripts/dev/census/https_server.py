"""Receive Census frames through ASGI and serve local TLS verification traffic."""

import argparse
import asyncio
import io
import os
from pathlib import Path
import sqlite3
import ssl

from contract import InvalidReport
from receiver import InvalidRequest, ReceiverUnavailable
from server import REQUEST_HEADER_BYTES, SUBMIT_PREFIX_BYTES, configured_receiver, process_frame


CONTENT_TYPE = b"application/octet-stream"
FRAME_HEADERS = {b"content-type", b"content-length", b"content-encoding", b"transfer-encoding"}


class HttpError(Exception):
    def __init__(self, status):
        self.status = status


class ClientDisconnected(Exception):
    pass


def frame_length(headers, maximum):
    fields = {}
    for key, value in headers:
        key = key.lower()
        if key in FRAME_HEADERS:
            if key in fields:
                raise HttpError(400)
            fields[key] = value
    if b"transfer-encoding" in fields or fields.get(b"content-encoding", b"identity").lower() != b"identity":
        raise HttpError(400)
    if fields.get(b"content-type", b"").lower() != CONTENT_TYPE:
        raise HttpError(415)
    length = fields.get(b"content-length", b"")
    if not 0 < len(length) <= 10 or not length.isdigit():
        raise HttpError(400)
    length = int(length)
    if length < REQUEST_HEADER_BYTES:
        raise HttpError(400)
    if length > maximum:
        raise HttpError(413)
    return length


async def read_frame(receive, length, timeout):
    frame = io.BytesIO()
    async with asyncio.timeout(timeout):
        while True:
            message = await receive()
            if message["type"] == "http.disconnect":
                raise ClientDisconnected
            if message["type"] != "http.request":
                raise HttpError(400)
            chunk = message.get("body", b"")
            if len(chunk) > length - frame.tell():
                raise HttpError(400)
            frame.write(chunk)
            if not message.get("more_body"):
                if frame.tell() != length:
                    raise HttpError(400)
                frame.seek(0)
                return frame


async def respond(send, status, body=b""):
    headers = [(b"cache-control", b"no-store"), (b"content-length", str(len(body)).encode("ascii"))]
    if body:
        headers.append((b"content-type", CONTENT_TYPE))
    if status == 405:
        headers.append((b"allow", b"POST"))
    try:
        await send({"type": "http.response.start", "status": status, "headers": headers})
        await send({"type": "http.response.body", "body": body})
    except OSError:
        pass


class CensusHttpsApp:
    def __init__(self, receiver, path="/census", max_inflight=4, body_timeout=3):
        if not path.startswith("/") or "?" in path or "#" in path or max_inflight < 1 or body_timeout <= 0:
            raise ValueError("Invalid Census HTTPS receiver settings")
        self.receiver = receiver
        self.path = path
        self.raw_path = path.encode("ascii")
        self.maximum = SUBMIT_PREFIX_BYTES + receiver.contract.limits["report_bytes"]
        self.max_inflight = max_inflight
        self.body_timeout = body_timeout
        self.active = 0

    def admit_frame(self, frame, length):
        def read(size):
            data = frame.read(size)
            if len(data) != size:
                raise EOFError
            return data

        try:
            return 200, process_frame(self.receiver, read, length)
        except (EOFError, InvalidRequest, InvalidReport, UnicodeError):
            return 400, b""
        except (ReceiverUnavailable, sqlite3.Error):
            return 503, b""
        except Exception:
            # Leave request data out of the server's exception log.
            return 500, b""

    def finish_admission(self, _future):
        self.active -= 1

    async def __call__(self, scope, receive, send):
        if scope["type"] != "http":
            raise RuntimeError("Census supports only the ASGI HTTP protocol")
        if scope.get("scheme") != "https":
            return await respond(send, 400)
        if (scope["path"] != self.path or scope.get("raw_path") not in (None, self.raw_path)
                or scope.get("query_string")):
            return await respond(send, 404)
        if scope["method"] != "POST":
            return await respond(send, 405)
        try:
            length = frame_length(scope["headers"], self.maximum)
        except HttpError as error:
            return await respond(send, error.status)
        if self.active >= self.max_inflight:
            return await respond(send, 503)

        self.active += 1
        worker = None
        deferred_release = False
        try:
            frame = await read_frame(receive, length, self.body_timeout)
            worker = asyncio.get_running_loop().run_in_executor(None, self.admit_frame, frame, length)
            status, reply = await asyncio.shield(worker)
        except asyncio.CancelledError:
            if worker is not None and not worker.done():
                # A cancelled request must keep its slot until its SQLite work finishes.
                worker.add_done_callback(self.finish_admission)
                deferred_release = True
            raise
        except ClientDisconnected:
            return
        except HttpError as error:
            status, reply = error.status, b""
        except TimeoutError:
            status, reply = 408, b""
        finally:
            if not deferred_release:
                self.active -= 1
        await respond(send, status, reply)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--php", type=Path, action="append", required=True, help="Trusted Census CLI build. Repeat for additional builds.")
    parser.add_argument("--state-directory", type=Path, required=True, help="Private Census storage directory")
    parser.add_argument("--certificate", type=Path, required=True, help="Loopback TLS certificate chain")
    parser.add_argument("--key", type=Path, required=True, help="Loopback TLS private key")
    parser.add_argument("--port", type=int, default=37419)
    parser.add_argument("--path", default="/census")
    parser.add_argument("--max-inflight", type=int, default=4)
    args = parser.parse_args()
    if not 0 < args.port < 65536:
        parser.error("Use a valid loopback TCP port")
    if "SSLKEYLOGFILE" in os.environ:
        parser.error("Census requires TLS key logging to be disabled")
    try:
        import uvicorn
    except ImportError:
        parser.error("The loopback launcher requires Uvicorn")
    try:
        app = CensusHttpsApp(configured_receiver(args.state_directory, args.php), args.path, args.max_inflight)
    except ValueError as error:
        parser.error(str(error))
    uvicorn.run(app, host="127.0.0.1", port=args.port, interface="asgi3", http="h11", ws="none", lifespan="off",
                proxy_headers=False, access_log=False, log_level="warning", server_header=False,
                ssl_certfile=str(args.certificate), ssl_keyfile=str(args.key), ssl_version=ssl.PROTOCOL_TLS_SERVER,
                limit_concurrency=2 * args.max_inflight, timeout_keep_alive=2)


if __name__ == "__main__":
    main()
