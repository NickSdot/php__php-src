"""Run with python3 -B test_catalogue.py /absolute/path/to/php /path/to/approved/archives."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from zipfile import ZipFile

from catalogue import archive_surface, read_releases
from contract import ReportContract


class CatalogueTest(unittest.TestCase):
    def test_public_archives_and_local_fallback(self):
        releases = read_releases()
        contract = ReportContract(json.loads(subprocess.check_output([PHP, "--census", "--build-rules"])))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            vendor = root / "vendor"
            metadata = vendor / "composer" / "installed.json"
            metadata.parent.mkdir(parents=True)
            (root / "composer.json").write_text("{}")
            packages = []
            for release in releases:
                name = release["name"]
                reference = release["reference"]
                prefix = f'{release["repository"].split("/")[1]}-{reference}'
                package = vendor / name
                with ZipFile(ARCHIVES / f"{reference}.zip") as archive:
                    self.assertEqual(archive_surface(archive, prefix), (name, release["surface_sha256"]))
                    for member in archive.infolist():
                        if member.is_dir():
                            continue
                        path = package / member.filename.split("/", 1)[1]
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_bytes(archive.read(member))
                packages.append({"name": name, "version": release["version"], "install-path": f"../{name}"})
            (root / "composer.lock").write_text(json.dumps({"packages": packages}))
            metadata.write_text(json.dumps({"packages": packages}))

            def report():
                payload = subprocess.check_output([PHP, "--census", "export", root])
                data = json.loads(payload)
                contract.validate_report(data, None, None)
                return data

            expected = [
                {"name": package["name"], "version": package["version"], "content": "verified_public"}
                for package in packages
            ]
            pristine = report()
            self.assertEqual(pristine["composer"]["packages"], expected)
            self.assertFalse(pristine["other_dependencies"]["functions"])

            package = vendor / packages[0]["name"]
            manifest = package / "composer.json"
            original = manifest.read_bytes()
            manifest.write_bytes(b" " + original)
            expected[0]["content"] = "locally_measured"
            self.assertEqual(report()["composer"]["packages"], expected)

            manifest.write_bytes(original)
            (package / "generated.php").write_text("<?php crc32('private archive test literal');")
            generated = report()
            self.assertEqual(generated["composer"]["packages"], expected)
            self.assertIn("crc32", generated["other_dependencies"]["functions"])

            shutil.rmtree(package)
            metadata.write_text(json.dumps({"packages": packages[1:]}))
            expected[0]["content"] = "locked_only"
            self.assertEqual(report()["composer"]["packages"], expected)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    PHP, ARCHIVES = map(Path, sys.argv[1:])
    unittest.main(argv=[sys.argv[0]])
