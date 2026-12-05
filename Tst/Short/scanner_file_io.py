#!/usr/bin/env python3
"""Linux regression tests for lambda lookahead on ordinary Singular input files."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest


LIST_COUNT = 1000
MIB = 1024 * 1024
NEUTRAL_COMMENT = b"// key => value\n"


def list_program(prefix=NEUTRAL_COMMENT, constructor=b""):
    assignment = b"l=" + constructor + b"(\na,\nb\n);\n"
    return (prefix + b"int a=1;int b=2;list l;\n"
            + assignment * LIST_COUNT + b"print(l[2]);quit;\n")


def measure_input_io(singular, label, contents):
    with tempfile.TemporaryDirectory(prefix="singular-file-io-") as work:
        source = Path(work).resolve() / "input.sing"
        trace = source.with_name("trace")
        source.write_bytes(contents)
        run = subprocess.run(
            ["strace", "-qq", "-s", "0", "-e", "trace=read,pread64,lseek",
             "-P", str(source), "-o", str(trace),
             singular, "-q", "--no-rc", str(source)],
            cwd=work, stdin=subprocess.DEVNULL, capture_output=True,
            env=dict(os.environ, LC_ALL="C"), timeout=60)
        if run.returncode or run.stdout != b"2\n" or run.stderr:
            raise AssertionError(f"{label} exited with {run.returncode}\n"
                                 f"stdout={run.stdout!r}\nstderr={run.stderr!r}")
        calls = trace.read_text()

    # -P restricts the trace to this input, excluding libraries and startup files.
    reads = re.findall(r"^(?:read|pread64)\(.*\)\s+=\s+(\d+)$", calls, re.MULTILINE)
    bytes_read = sum(map(int, reads))
    if not bytes_read:
        raise AssertionError(f"strace recorded no bytes read from the input file for {label}")
    seeks = sum(line.startswith("lseek(") for line in calls.splitlines())
    print(f"{label}  seeks={seeks}  bytes_read={bytes_read}", file=sys.stderr, flush=True)
    return seeks, bytes_read


class ScannerFileIO(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # list(a,b) has the same value and line layout without an ambiguous '('.
        control, _ = measure_input_io(cls.singular, "list() control",
                                      list_program(constructor=b"list"))
        # Allow one extra seek per four lists. The regression added two per list.
        cls.seek_limit = control + LIST_COUNT // 4

    def test_ordinary_arrows(self):
        for label, prefix in (
            ("hash-table arrow", b'htable h=htable("key"->1);\n'),
            ("commented arrow", b"// key -> value\n"),
            ("commented lambda", b"// example (x) -> { return(x); }\n"),
        ):
            with self.subTest(case=label):
                seeks, _ = measure_input_io(self.singular, label, list_program(prefix))
                self.assertLessEqual(seeks, self.seek_limit, "extra seeks on ordinary lists")

    def test_eight_mib_boundary(self):
        # Only the padding after quit changes. Allow ample read-ahead for the
        # 12 KiB program, but catch the former full-file scan at exactly 8 MiB.
        program = list_program()
        for size in (8 * MIB, 8 * MIB + 1):
            with self.subTest(file_size=size):
                seeks, bytes_read = measure_input_io(
                    self.singular, f"{size} bytes", program.ljust(size))
                self.assertLessEqual(bytes_read, MIB, "excessive reads past quit")
                self.assertLessEqual(seeks, self.seek_limit, "extra seeks on ordinary lists")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--singular", type=Path, required=True, help="path to the Singular binary")
    ScannerFileIO.singular = parser.parse_args().singular.resolve()
    unittest.main(argv=[sys.argv[0]], verbosity=2)
