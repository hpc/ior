#!/usr/bin/env python3
"""Check mdtest's exit status with matching and mismatched data signatures."""

from pathlib import Path
import re
import subprocess
import sys
import tempfile


binary = str(Path("../mdtest").resolve())


def run(*args):
    return subprocess.run([binary, *args], stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, universal_newlines=True,
                          timeout=60)


help_text = run("-h").stdout
apis = re.search(r"API for I/O \[([^]]+)\]", help_text)
if not apis:
    raise AssertionError(help_text)
if "POSIX" not in apis.group(1).split("|"):
    sys.exit(77)

with tempfile.TemporaryDirectory(prefix="mdtest-exit-") as directory:
    common = ["-a", "POSIX", "-F", "-d", directory]
    create = run(*common, "-C", "-n", "256", "-w", "16", "-G", "123")
    create.check_returncode()

    for files, signature, expected in [(256, 123, 0), (1, 124, 1), (256, 124, 256)]:
        result = run(*common, "-E", "-n", str(files), "-e", "16", "-X",
                     "-G", str(signature))
        counts = re.findall(r"verifying the data on read \((\d+) errors", result.stdout)
        if (counts != ([str(expected)] if expected else []) or
                result.returncode != min(expected, 255)):
            raise AssertionError("expected %d errors, status %d\n%s" %
                                 (expected, result.returncode, result.stdout))
