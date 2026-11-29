"""Local reference receiver for the Census monthly admission protocol."""

from contextlib import closing, contextmanager
from datetime import datetime, timezone
import hashlib
import hmac
import json
import math
import os
from pathlib import Path
import re
import secrets
import sqlite3
import stat
import time

from contract import ReportAdmission, check_wire_limit


TOKEN_BYTES = 32
HEX_ID = re.compile(r"[a-f0-9]{64}")
DEDUP_DOMAIN = b"PHP Census deduplication id v1\0"
PROTOCOL = 1
LEASE_SECONDS = 90


class InvalidRequest(ValueError):
    pass


class ReceiverUnavailable(RuntimeError):
    pass


def deduplication_id(token):
    if type(token) is not bytes or len(token) != TOKEN_BYTES:
        raise InvalidRequest("Invalid Census authorization")
    return hashlib.sha256(DEDUP_DOMAIN + token).hexdigest()


def authenticate(protocol, token, dedup_id):
    if type(protocol) is not int or protocol != PROTOCOL:
        raise InvalidRequest("Unsupported Census protocol")
    if type(dedup_id) is not str or not HEX_ID.fullmatch(dedup_id):
        raise InvalidRequest("Invalid Census authorization")
    if not hmac.compare_digest(deduplication_id(token), dedup_id):
        raise InvalidRequest("Invalid Census authorization")


def private_database(directory, create=True):
    directory = Path(directory).absolute()
    if create:
        directory.mkdir(mode=0o700, exist_ok=True)
    root = os.open(directory, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC)
    try:
        info = os.fstat(root)
        if info.st_uid != os.geteuid() or info.st_mode & 0o077:
            raise PermissionError("Census receiver requires a private storage directory")
        flags = os.O_RDWR | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
        if create:
            flags |= os.O_CREAT
        database = os.open("receiver.sqlite3", flags, 0o600, dir_fd=root)
        try:
            info = os.fstat(database)
            if (not stat.S_ISREG(info.st_mode) or info.st_uid != os.geteuid()
                    or info.st_mode & 0o077 or info.st_nlink != 1):
                raise PermissionError("Census receiver requires a private regular database")
        finally:
            os.close(database)
        os.fsync(root)
    finally:
        os.close(root)
    return directory / "receiver.sqlite3"


@contextmanager
def database_connection(path, write=False, erase=False):
    with closing(sqlite3.connect(path, timeout=5, isolation_level=None)) as database, database:
        database.execute("PRAGMA synchronous = FULL")
        if erase:
            database.execute("PRAGMA secure_delete = ON")
        database.execute("BEGIN IMMEDIATE" if write else "BEGIN")
        yield database


def ensure_retention_limit(database):
    database.execute("""
        CREATE TABLE IF NOT EXISTS retention_limit (
            singleton INTEGER PRIMARY KEY CHECK (singleton = 1),
            first_period TEXT NOT NULL
        ) WITHOUT ROWID
    """)


def utc_period(now):
    return datetime.fromtimestamp(now, timezone.utc).date().isoformat()[:7]


class Receiver:
    def __init__(self, directory, build_rules, clock=time.time):
        self.contract = ReportAdmission(build_rules)
        self.database_path = private_database(directory)
        self.clock = clock
        with closing(sqlite3.connect(self.database_path, timeout=5)) as database, database:
            database.executescript("""
                CREATE TABLE IF NOT EXISTS leases (
                    dedup_id TEXT NOT NULL,
                    period TEXT NOT NULL,
                    lease TEXT NOT NULL,
                    expires REAL NOT NULL,
                    PRIMARY KEY (dedup_id, period)
                ) WITHOUT ROWID;
                CREATE INDEX IF NOT EXISTS lease_expiration ON leases (expires);
                CREATE TABLE IF NOT EXISTS accepted (
                    dedup_id TEXT NOT NULL,
                    period TEXT NOT NULL,
                    receipt TEXT NOT NULL,
                    report TEXT NOT NULL,
                    PRIMARY KEY (dedup_id, period)
                ) WITHOUT ROWID;
            """)
            ensure_retention_limit(database)

    def connection(self, write=False):
        return database_connection(self.database_path, write)

    def admission_period(self, database):
        now = self.clock()
        month = utc_period(now)
        limit = database.execute("SELECT first_period FROM retention_limit WHERE singleton = 1").fetchone()
        if limit and month < limit[0]:
            raise ReceiverUnavailable("Census receiver clock is behind its retention limit")
        return now, month

    @staticmethod
    def accepted(database, dedup_id, period):
        row = database.execute("SELECT receipt FROM accepted WHERE dedup_id = ? AND period = ?",
                               (dedup_id, period)).fetchone()
        return {"status": "accepted", "period": period, "receipt": row[0]} if row else None

    @staticmethod
    def pending(database, dedup_id, period):
        return database.execute("SELECT lease, expires FROM leases WHERE dedup_id = ? AND period = ?",
                                (dedup_id, period)).fetchone()

    @staticmethod
    def retry(period, delay=1):
        return {"status": "retry", "period": period, "retry_after": min(LEASE_SECONDS, max(1, math.ceil(delay)))}

    def preflight(self, protocol, token, dedup_id):
        authenticate(protocol, token, dedup_id)
        with self.connection(write=True) as database:
            now, period = self.admission_period(database)
            accepted = self.accepted(database, dedup_id, period)
            if accepted:
                return accepted
            pending = self.pending(database, dedup_id, period)
            if pending and pending[1] > now:
                return self.retry(period, pending[1] - now)
            database.execute("DELETE FROM leases WHERE expires <= ?", (now,))
            lease = secrets.token_hex(TOKEN_BYTES)
            database.execute("INSERT INTO leases VALUES (?, ?, ?, ?)",
                             (dedup_id, period, lease, now + LEASE_SECONDS))
            return {"status": "lease", "period": period, "lease": lease, "expires_in": LEASE_SECONDS}

    def submission_status(self, database, dedup_id, lease):
        now, period = self.admission_period(database)
        accepted = self.accepted(database, dedup_id, period)
        if accepted:
            return period, accepted
        pending = self.pending(database, dedup_id, period)
        if not pending or pending[1] <= now:
            return period, self.retry(period)
        if not hmac.compare_digest(pending[0], lease):
            return period, self.retry(period, pending[1] - now)
        return period, None

    def submit(self, protocol, token, dedup_id, lease, payload, encoding="identity"):
        authenticate(protocol, token, dedup_id)
        if type(lease) is not str or not HEX_ID.fullmatch(lease):
            raise InvalidRequest("Invalid Census lease")
        check_wire_limit(payload, encoding, self.contract.limits["report_bytes"])
        with self.connection() as database:
            period, status = self.submission_status(database, dedup_id, lease)
        if status:
            return status

        # Validation can take longer than preflight. Check the month and lease again inside the commit.
        report = self.contract.validate(payload, encoding, period, dedup_id)
        serialized = json.dumps(report, ensure_ascii=False, sort_keys=True, separators=(",", ":"))
        with self.connection(write=True) as database:
            current_period, status = self.submission_status(database, dedup_id, lease)
            if status:
                return status
            if current_period != period:
                return self.retry(current_period)
            receipt = secrets.token_hex(TOKEN_BYTES)
            database.execute("INSERT INTO accepted VALUES (?, ?, ?, ?)", (dedup_id, period, receipt, serialized))
            database.execute("DELETE FROM leases WHERE dedup_id = ? AND period = ?", (dedup_id, period))
            return {"status": "accepted", "period": period, "receipt": receipt}
