"""Run with python3 -B test_receiver.py /absolute/path/to/php."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
from copy import deepcopy
from datetime import datetime, timezone
import gzip
import json
import os
from pathlib import Path
import secrets
import sqlite3
import subprocess
import sys
import tempfile
import unittest

from contract import InvalidReport
from receiver import InvalidRequest, LEASE_SECONDS, PROTOCOL, Receiver, ReceiverUnavailable, deduplication_id
from retention import erase_payloads, prune_closed_months


class ReceiverTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with tempfile.TemporaryDirectory() as directory:
            fixture = Path(directory) / "source"
            fixture.mkdir()
            (fixture / "sample.php").write_text(r"""<?php
                class let { const NAMESPACE = 1; public array $privateCanary = []; }
                class PrivateHandlerCanary implements SessionHandlerInterface, SessionUpdateTimestampHandlerInterface {
                    public function read(string $id): string|false { return ''; }
                    public function validateId(string $id): bool { return true; }
                }
                let::class;
                $rows = [(int) 1];
                isset($rows[0]);
                $numeric = '002';
                ++$numeric;
                stream_filter_append($stream, 'dechunk', params: []);
                $function = strlen(...);
                if (function_exists('strlen')) { strlen('x'); }
                ob_start(static fn () => 'PrivateOutputCanary');
                unserialize('S:1:"x";');
                (new \DOMImplementation)->getFeature('xml', '1.0');
                (new \ReflectionClass(let::class))->getConstant('NAMESPACE');
                \PDO::FB_ATTR_DATE_FORMAT;
                const PrivateConstantCanary = 1;
                define('PrivateConstantCanary', 2);
            """)
            (fixture / "php.ini").write_text(
                "max_execution_time=60\ndisplay_errors=stderr\nerror_log=/private/path\n"
                "disable_functions=strlen,private_canary\ndisable_classes=DateTime,PrivateCanary\n"
                "session.sid_length=64\nerror_reporting=E_ALL & ~E_DEPRECATED\n"
            )
            (fixture / "composer.json").write_text('{"autoload":{"psr-4":{"Private\\\\":"src/"}}}')
            vendor = fixture / "vendor"
            vendor.mkdir()
            (vendor / "dependency.php").write_text("<?php json_encode([1, 2, 3]);")
            (fixture / "malformed.php").write_text("<?php function broken(")
            cls.report = json.loads(subprocess.check_output([PHP, "--census", "export", fixture]))
            home = Path(directory) / "home"
            home.mkdir()
            subprocess.run([PHP, "--census", fixture], check=True, env={**os.environ, "HOME": str(home), "XDG_STATE_HOME": ""})
            [snapshot] = home.glob("**/php-census/*/snapshot-*.json")
            cls.native_report = snapshot.read_bytes()
            cls.native_token = snapshot.with_name("token").read_bytes()
        cls.rules = json.loads(subprocess.check_output([PHP, "--census", "--build-rules"]))

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.directory = self.root / "receiver"
        self.now = datetime(2026, 1, 31, 23, 57, tzinfo=timezone.utc).timestamp()
        self.receiver = Receiver(self.directory, self.rules, self.clock)
        self.token = secrets.token_bytes(32)
        self.dedup_id = deduplication_id(self.token)
        self.credentials = (PROTOCOL, self.token, self.dedup_id)

    def clock(self):
        return self.now

    def preflight(self):
        return self.receiver.preflight(*self.credentials)

    def payload(self, period, mutator=None):
        report = deepcopy(self.report)
        report["period"] = period
        report["dedup_id"] = self.dedup_id
        if mutator:
            mutator(report)
        return json.dumps(report, ensure_ascii=False, separators=(",", ":")).encode()

    def submit(self, lease, payload=None, encoding="identity"):
        if payload is None:
            payload = self.payload(lease["period"])
        return self.receiver.submit(*self.credentials, lease["lease"], payload, encoding)

    def stored(self):
        with closing(sqlite3.connect(self.receiver.database_path)) as database:
            return database.execute("SELECT period, receipt, report FROM accepted ORDER BY period").fetchall()

    def test_native_snapshot_uses_the_same_authorization_and_report_contract(self):
        report = json.loads(self.native_report)
        self.assertEqual(deduplication_id(self.native_token), report["dedup_id"])
        self.now = datetime.fromisoformat(report["period"] + "-01T12:00:00+00:00").timestamp()
        self.credentials = (PROTOCOL, self.native_token, report["dedup_id"])
        lease = self.preflight()
        self.assertEqual(self.submit(lease, self.native_report)["status"], "accepted")

    def test_concurrent_preflight_grants_one_lease(self):
        with ThreadPoolExecutor(max_workers=12) as pool:
            responses = list(pool.map(lambda _: self.preflight(), range(24)))
        claims = [response for response in responses if response["status"] == "lease"]
        retries = [response for response in responses if response["status"] == "retry"]
        self.assertEqual(len(claims), 1)
        self.assertEqual(len(retries), 23)
        self.assertTrue(all(0 < reply["retry_after"] <= LEASE_SECONDS for reply in retries))
        self.assertFalse(self.stored())

    def test_first_report_is_immutable_under_concurrent_and_repeated_submission(self):
        lease = self.preflight()
        payload = self.payload(lease["period"])
        other = self.payload(lease["period"], lambda data: data["application"]["syntax"].update({"(int)": "2-5"}))
        with ThreadPoolExecutor(max_workers=8) as pool:
            replies = list(pool.map(lambda body: self.submit(lease, body), [payload, other] * 8))
            self.assertTrue(all(reply == replies[0] for reply in replies))
            self.assertEqual(replies[0]["status"], "accepted")
            repeats = list(pool.map(lambda _: self.submit(lease, payload), range(1000)))
            self.assertTrue(all(reply == replies[0] for reply in repeats))
        [(period, receipt, stored)] = self.stored()
        self.assertEqual(period, lease["period"])
        self.assertEqual(receipt, replies[0]["receipt"])
        self.assertIn(json.loads(stored), (json.loads(payload), json.loads(other)))
        self.assertNotIn(self.token.hex(), stored)
        self.assertNotIn("Private", stored)

    def test_response_loss_and_restart_return_the_original_receipt(self):
        lease = self.preflight()
        self.submit(lease)  # Simulate a response lost after the database commit.
        [(period, receipt, _)] = self.stored()
        self.receiver = Receiver(self.directory, self.rules, self.clock)
        self.assertEqual(self.preflight(), {"status": "accepted", "period": period, "receipt": receipt})

    def test_separate_tokens_have_separate_monthly_slots(self):
        first = self.submit(self.preflight())
        self.token = secrets.token_bytes(32)
        self.dedup_id = deduplication_id(self.token)
        self.credentials = (PROTOCOL, self.token, self.dedup_id)
        second = self.submit(self.preflight())
        self.assertEqual(first["period"], second["period"])
        self.assertNotEqual(first["receipt"], second["receipt"])
        self.assertEqual(len(self.stored()), 2)

    def test_multiple_builds_use_one_complete_contract_and_one_monthly_slot(self):
        variant = deepcopy(self.rules)
        variant_environment = variant["report_vocabulary"]["environment"]
        variant_environment["debug_build"] = not variant_environment["debug_build"]
        del variant["functions"]["unserialize"]
        self.receiver = Receiver(self.directory, [self.rules, variant], self.clock)
        lease = self.preflight()

        def change_build(report):
            report["environment"]["debug_build"] = variant_environment["debug_build"]

        mixed = self.payload(lease["period"], change_build)
        with self.assertRaises(InvalidReport):
            self.submit(lease, mixed)
        self.assertFalse(self.stored())

        def variant_report(report):
            change_build(report)
            del report["application"]["functions"]["unserialize"]

        second = self.payload(lease["period"], variant_report)
        accepted = self.submit(lease, second)
        self.assertEqual(accepted["status"], "accepted")
        self.assertEqual(self.submit(lease), accepted)
        self.assertEqual([json.loads(row[2]) for row in self.stored()], [json.loads(second)])

    def test_multiple_builds_preserve_each_decoded_size_limit(self):
        lease = self.preflight()
        payload = self.payload(lease["period"])
        smaller, larger = deepcopy(self.rules), deepcopy(self.rules)
        smaller["report_limits"]["report_bytes"] = len(payload) - 1
        larger_environment = larger["report_vocabulary"]["environment"]
        larger_environment["debug_build"] = not larger_environment["debug_build"]
        self.receiver = Receiver(self.directory, [smaller, larger], self.clock)
        with self.assertRaises(InvalidReport):
            self.submit(lease, gzip.compress(payload), "gzip")
        self.assertFalse(self.stored())

    def test_failed_commit_rolls_back_partial_acceptance(self):
        lease = self.preflight()
        with self.receiver.connection(write=True) as database:
            database.execute("""
                CREATE TRIGGER synthetic_failure BEFORE DELETE ON leases
                BEGIN SELECT RAISE(ABORT, 'synthetic failure'); END
            """)
        with self.assertRaises(sqlite3.IntegrityError):
            self.submit(lease)
        self.assertFalse(self.stored())
        with self.receiver.connection(write=True) as database:
            database.execute("DROP TRIGGER synthetic_failure")
        self.assertEqual(self.submit(lease)["status"], "accepted")

    def test_lease_expiration_and_month_rollover(self):
        lease = self.preflight()
        self.now += LEASE_SECONDS
        self.assertEqual(self.submit(lease)["status"], "retry")
        replacement = self.preflight()
        self.assertNotEqual(replacement["lease"], lease["lease"])
        self.assertEqual(replacement["period"], lease["period"])
        self.assertEqual(self.submit(lease)["status"], "retry")
        self.assertEqual(self.submit(replacement)["status"], "accepted")
        self.now = datetime(2026, 2, 1, tzinfo=timezone.utc).timestamp()
        next_lease = self.preflight()
        self.assertEqual(next_lease["period"], "2026-02")
        self.assertEqual(self.submit(next_lease)["status"], "accepted")
        self.assertEqual([row[0] for row in self.stored()], ["2026-01", "2026-02"])

    def test_expiration_during_validation_never_commits(self):
        lease = self.preflight()
        validate = self.receiver.contract.validate

        def slow_validation(*args):
            report = validate(*args)
            self.now += LEASE_SECONDS
            return report

        self.receiver.contract.validate = slow_validation
        self.assertEqual(self.submit(lease)["status"], "retry")
        self.assertFalse(self.stored())

    def test_erasing_current_payload_keeps_the_slot_and_receipt(self):
        lease = self.preflight()
        accepted = self.submit(lease)
        cutoff = lease["period"]
        self.assertIn(b'"unserialize"', self.receiver.database_path.read_bytes())
        self.assertEqual(erase_payloads(self.directory, cutoff, self.clock), {"through_month": cutoff, "payloads_erased": 1})
        self.assertEqual(erase_payloads(self.directory, cutoff, self.clock)["payloads_erased"], 0)
        self.assertNotIn(b'"unserialize"', self.receiver.database_path.read_bytes())

        self.receiver = Receiver(self.directory, self.rules, self.clock)
        self.assertEqual(self.preflight(), accepted)
        self.assertEqual(self.submit(lease), accepted)
        self.assertEqual(self.stored(), [(cutoff, accepted["receipt"], "")])

    def test_pruned_closed_month_cannot_reopen_after_clock_rollback(self):
        previous_time = self.now
        previous_lease = self.preflight()
        self.submit(previous_lease)
        self.now = datetime(2026, 2, 1, tzinfo=timezone.utc).timestamp()
        current = self.submit(self.preflight())
        # An older reference database lacks the retention limit table.
        with self.receiver.connection(write=True) as database:
            database.execute("DROP TABLE retention_limit")
        result = prune_closed_months(self.directory, "2026-02", self.clock)
        self.assertEqual(result, {"before_month": "2026-02", "slots_removed": 1, "leases_removed": 0})
        self.assertEqual([row[0] for row in self.stored()], ["2026-02"])
        self.assertEqual(prune_closed_months(self.directory, "2026-01", self.clock)["slots_removed"], 0)
        self.receiver = Receiver(self.directory, self.rules, self.clock)
        self.assertEqual(self.preflight(), current)
        self.now = previous_time
        with self.assertRaises(ReceiverUnavailable):
            self.preflight()
        with self.assertRaises(ReceiverUnavailable):
            self.submit(previous_lease)
        self.assertEqual([row[0] for row in self.stored()], ["2026-02"])

    def test_pruning_and_the_period_limit_commit_together(self):
        accepted = self.submit(self.preflight())
        self.now = datetime(2026, 2, 1, tzinfo=timezone.utc).timestamp()
        with self.receiver.connection(write=True) as database:
            database.execute("""
                CREATE TRIGGER refuse_limit BEFORE INSERT ON retention_limit
                BEGIN SELECT RAISE(ABORT, 'synthetic failure'); END
            """)
        with self.assertRaises(sqlite3.IntegrityError):
            prune_closed_months(self.directory, "2026-02", self.clock)
        self.assertEqual([row[1] for row in self.stored()], [accepted["receipt"]])
        with self.receiver.connection() as database:
            self.assertIsNone(database.execute("SELECT first_period FROM retention_limit").fetchone())

    def test_retention_rejects_future_cutoffs_and_missing_storage(self):
        self.submit(self.preflight())
        original = self.stored()
        for cutoff in ("2026-02", "2026-1", "0000-01"):
            with self.subTest(cutoff=cutoff):
                with self.assertRaises(ValueError):
                    erase_payloads(self.directory, cutoff, self.clock)
                with self.assertRaises(ValueError):
                    prune_closed_months(self.directory, cutoff, self.clock)
        self.assertEqual(self.stored(), original)
        missing = self.root / "missing"
        with self.assertRaises(OSError):
            erase_payloads(missing, "2026-01", self.clock)
        self.assertFalse(missing.exists())

    def test_authentication_rejects_wrong_token_or_protocol(self):
        lease = self.preflight()
        with self.assertRaises(InvalidRequest):
            self.receiver.preflight(PROTOCOL, secrets.token_bytes(32), self.dedup_id)
        with self.assertRaises(InvalidRequest):
            self.receiver.preflight(True, self.token, self.dedup_id)
        with self.assertRaises(InvalidRequest):
            self.receiver.submit(PROTOCOL, b"short", self.dedup_id, lease["lease"], b"{}")
        self.assertFalse(self.stored())

    def test_strict_reports_reject_private_fields_and_bad_shapes(self):
        lease = self.preflight()

        def private_function(report):
            report["other_dependencies"]["functions"]["private_canary"] = {"calls": [], "other_uses": {}}

        def wrong_parameter(report):
            report["application"]["functions"]["stream_filter_append"]["calls"][0]["arguments"][1]["parameter"] = "private"

        def wrong_selector_context(report):
            report["application"]["functions"]["stream_filter_append"]["calls"][0]["arguments"][3]["public_selector"] = "dechunk"

        def duplicate_tuple(report):
            rows = report["application"]["array_offsets"]
            rows.append({**rows[0], "count": "2-5"})

        def invalid_composer_package(report):
            report["composer"]["packages"] = [{"name": "private/project", "version": "1.0", "content": "verified_public"}]

        for mutator in (
            private_function, wrong_parameter, wrong_selector_context, duplicate_tuple, invalid_composer_package,
            lambda report: report.update({"raw_ast": "private"}),
            lambda report: report.update({"php_version": "1.0.0"}),
            lambda report: report.update({"period": "2026-02"}),
            lambda report: report.update({"dedup_id": "0" * 64}),
            lambda report: report["environment"]["ini"]["max_execution_time"].update({"value": 47}),
            lambda report: report["environment"]["ini"]["max_execution_time"].update({"value": False}),
            lambda report: report["environment"]["ini"]["disable_functions"]["value"]["known"].append("private_canary"),
            lambda report: report["environment"]["ini"]["disable_classes"]["value"]["known"].append("strlen"),
            lambda report: report["environment"]["ini"]["session.sid_length"].update({"value": 257}),
            lambda report: report["environment"]["ini"]["error_reporting"].update({"value": ["E_WARNING", "private_canary"]}),
            lambda report: report["environment"]["extensions"]["compiled_in"].append("private_canary"),
            lambda report: report["environment"]["extensions"].update({"configured": ["private_canary"]}),
            lambda report: report["environment"]["extensions"].update({"required": ["pdo", "pdo"]}),
            lambda report: report["environment"]["extensions"].update({"referenced": None}),
            lambda report: report["environment"]["build"].update({"configure_command": "private_canary"}),
            lambda report: report["application"]["keyword_matches"].update({"private": {"class_declaration": "1"}}),
            lambda report: report["application"]["increments"][0].update({"operand_types": ["object"]}),
            lambda report: report["application"]["functions"]["strlen"]["calls"][0].update({"guard": "extension_loaded"}),
            lambda report: report["application"]["functions"]["ob_start"]["calls"][0]["relations"][0].update({"callback": "private_canary"}),
            lambda report: report["application"]["functions"]["ob_start"]["calls"][0]["relations"][0].update({"transitive_output": 1}),
            lambda report: report["application"]["functions"]["strlen"]["calls"][0].update({"relations": []}),
            lambda report: report["application"]["functions"]["unserialize"]["calls"][0]["arguments"][0]["traits"].append("private_canary"),
            lambda report: report["application"]["functions"]["strlen"]["calls"][0]["arguments"][0]["traits"].append("serialized_uppercase_s"),
            lambda report: report["application"]["methods"]["DOMImplementation::getFeature"]["calls"][0].update({"resolution": "confirmed"}),
            lambda report: report["application"]["methods"]["ReflectionClass::getConstant"]["calls"][0]["relations"][0].update({"object_relation": "same_class"}),
            lambda report: report["application"]["methods"]["ReflectionClass::getConstant"]["calls"][0]["relations"][0].update({"member": "private_canary"}),
            lambda report: report["application"]["symbols"]["class_constants"].update({"PDO::PRIVATE_CANARY": {"read": "1"}}),
            lambda report: report["application"]["constant_redeclarations"][0].update({
                "declarations": ["class_constant", "define_call"],
            }),
            lambda report: report["application"]["architecture"]["declarations"][0].update({"extends": "PrivateName"}),
            lambda report: report["application"]["architecture"]["properties"][0].update({"name": "PrivateName"}),
            lambda report: report["application"]["architecture"].update({"psr4": {"path": "PrivateDirectory"}}),
            lambda report: report["application"]["architecture"].update({"files": "0"}),
            lambda report: report["coverage"]["application"].update({"complete": True}),
        ):
            with self.subTest(mutator=mutator.__name__), self.assertRaises(InvalidReport):
                self.submit(lease, self.payload(lease["period"], mutator))
        self.assertFalse(self.stored())
        self.assertEqual(self.submit(lease)["status"], "accepted")
        report = json.loads(self.stored()[0][2])
        self.assertEqual(report["coverage"]["application"]["files_failed"], "1")
        self.assertFalse(report["coverage"]["application"]["complete"])
        session_interfaces = {"SessionHandlerInterface", "SessionUpdateTimestampHandlerInterface"}
        if session_interfaces <= set(self.rules["symbols"]["interfaces"]):
            rows = report["application"]["architecture"]["declarations"]
            methods = [row["public_interface_methods"] for row in rows if session_interfaces <= set(row.get("implements", []))]
            self.assertEqual(methods, [["SessionHandlerInterface::read", "SessionUpdateTimestampHandlerInterface::validateId"]])
        self.assertEqual(report["application"]["increments"], [{
            "operator": "++", "count": "1", "operand_types": ["string"], "traits": ["numeric"],
        }])
        self.assertEqual(report["application"]["guards"], {"function_exists": "1"})
        self.assertEqual(report["application"]["functions"]["strlen"]["calls"][0]["guard"], "function_exists")
        callback = report["application"]["functions"]["ob_start"]["calls"][0]
        self.assertEqual(callback["arguments"][0]["types"], ["object"])
        self.assertEqual(callback["relations"], [{
            "kind": "callback_effect", "return_types": ["string"], "direct_output": False,
            "transitive_output": False, "fallthrough": False,
        }])
        data = report["application"]["functions"]["unserialize"]["calls"][0]["arguments"][0]
        self.assertEqual(data["traits"], ["multiple_bytes", "serialized_uppercase_s"])
        member = report["application"]["methods"]["ReflectionClass::getConstant"]["calls"][0]["relations"]
        self.assertEqual(member, [{
            "kind": "reflected_member", "member_static": True, "object_relation": "unknown",
            "member_exists": True, "default_value": "unknown",
        }])
        self.assertEqual(report["application"]["constant_redeclarations"], [{
            "declarations": ["global_constant", "define_call"], "overlap": "same_path", "count": "1",
        }])

    def test_strict_json_and_compression_limits(self):
        lease = self.preflight()
        payload = self.payload(lease["period"])
        bodies = [
            (b'{"period":"2026-01",' + payload[1:], "identity"),
            (b'{"key":{"dup":1,"dup":2}}', "identity"),
            (b'{"value":NaN}', "identity"),
            (b"[" * 33 + b"]" * 33, "identity"),
            (b"\xff", "identity"),
            (b"x" * (self.rules["report_limits"]["report_bytes"] + 1), "identity"),
            (gzip.compress(b" " * (self.rules["report_limits"]["report_bytes"] + 1)), "gzip"),
            (gzip.compress(payload) + gzip.compress(b" "), "gzip"),
            (gzip.compress(payload)[:-5], "gzip"),
            (b"x" * (1024 * 1024 + 1), "gzip"),
        ]
        for index, (body, encoding) in enumerate(bodies):
            with self.subTest(index=index), self.assertRaises(InvalidReport):
                self.submit(lease, body, encoding)
        self.assertFalse(self.stored())
        self.assertEqual(self.submit(lease, gzip.compress(payload), "gzip")["status"], "accepted")

    def test_storage_permissions_and_symlinks(self):
        self.assertEqual(self.directory.stat().st_mode & 0o777, 0o700)
        self.assertEqual(self.receiver.database_path.stat().st_mode & 0o777, 0o600)
        public = self.root / "public"
        public.mkdir()
        public.chmod(0o755)
        with self.assertRaises(PermissionError):
            Receiver(public, self.rules, self.clock)
        alias = self.root / "link"
        alias.symlink_to(self.directory, target_is_directory=True)
        with self.assertRaises(OSError):
            Receiver(alias, self.rules, self.clock)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Usage: python3 -B test_receiver.py /absolute/path/to/php")
    PHP = Path(sys.argv.pop()).resolve(strict=True)
    unittest.main(verbosity=2)
