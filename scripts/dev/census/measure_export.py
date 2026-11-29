"""Measure isolated Census export processes against fixed source trees."""

import argparse
import gzip
import json
import os
from pathlib import Path
import re
import statistics
import subprocess
import sys
import tempfile
import time


def export(binary, source, environment):
    with tempfile.TemporaryFile() as stdout, tempfile.TemporaryFile() as stderr:
        before = time.monotonic()
        child = os.posix_spawn(binary, [binary, "--census", "export", source], environment, file_actions=[
            (os.POSIX_SPAWN_DUP2, stdout.fileno(), 1),
            (os.POSIX_SPAWN_DUP2, stderr.fileno(), 2),
        ])
        _, status, usage = os.wait4(child, 0)
        seconds = time.monotonic() - before
        if status:
            raise RuntimeError(f"Census export exited with status {os.waitstatus_to_exitcode(status)}")
        stdout.seek(0)
        stderr.seek(0)
        rss_bytes = usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024
        return stdout.read(), stderr.read(), seconds, rss_bytes


def measure(binary, label, source, iterations, environment, preload, library):
    report, diagnostics, first_seconds, first_rss = export(binary, source, environment)
    if diagnostics:
        raise RuntimeError(f"Census produced diagnostics while measuring {label}")
    warm_seconds = []
    warm_rss = []
    for _ in range(iterations):
        warm_report, diagnostics, seconds, rss = export(binary, source, environment)
        if diagnostics or warm_report != report:
            raise RuntimeError(f"Repeated Census exports differed for {label}")
        warm_seconds.append(seconds)
        warm_rss.append(rss)
    measured = {**environment, preload: str(library), "PHP_CENSUS_MEASURE_ROOT": str(source).rstrip("/") + "/"}
    measured_report, diagnostics, _, _ = export(binary, source, measured)
    recorded = re.fullmatch(rb"Census fixture bytes read: ([0-9]+)\n", diagnostics)
    if recorded is None or measured_report != report:
        raise RuntimeError(f"Read counting failed for {label}")
    return {
        "fixture": label,
        "first_seconds": round(first_seconds, 4),
        "warm_median_seconds": round(statistics.median(warm_seconds), 4),
        "first_peak_rss_bytes": first_rss,
        "warm_median_peak_rss_bytes": statistics.median(warm_rss),
        "fixture_bytes_read": int(recorded[1]),
        "json_bytes": len(report),
        "gzip_bytes": len(gzip.compress(report, compresslevel=9, mtime=0)),
        "coverage": json.loads(report)["coverage"],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("php", type=Path, help="Census-enabled PHP CLI binary")
    parser.add_argument("fixture", nargs="+", metavar="LABEL=PATH", help="Name and path of a fixed source tree")
    parser.add_argument("--warm-runs", type=int, default=3)
    args = parser.parse_args()
    if args.warm_runs < 1:
        parser.error("Specify at least one warm run")
    if sys.platform not in ("darwin", "linux"):
        parser.error("The read probe requires macOS or Linux")
    fixtures = []
    for fixture in args.fixture:
        label, _, path = fixture.partition("=")
        if not label or not path or not Path(path).is_dir():
            parser.error("Each fixture needs a label and an existing directory")
        fixtures.append((label, Path(path).resolve()))
    binary = args.php.resolve(strict=True)
    if sys.platform == "darwin":
        preload, suffix, compiler_flags = "DYLD_INSERT_LIBRARIES", ".dylib", ["-dynamiclib"]
    else:
        preload, suffix, compiler_flags = "LD_PRELOAD", ".so", ["-shared", "-fPIC", "-ldl"]
    environment = os.environ.copy()
    environment.pop(preload, None)
    with tempfile.TemporaryDirectory(prefix="census-measure-") as directory:
        library = Path(directory) / ("measure_read" + suffix)
        source = Path(__file__).with_name("measure_read.c")
        subprocess.run(["cc", "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-o", library, source,
                        *compiler_flags], check=True)
        for label, path in fixtures:
            result = measure(binary, label, path, args.warm_runs, environment, preload, library)
            print(json.dumps(result), flush=True)


if __name__ == "__main__":
    main()
