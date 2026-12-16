#!/usr/bin/env python3
"""Check IOR verification status and the incompressible packet payload."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


binary = str(Path(sys.argv[1]).resolve())
env = os.environ.copy()
env["LC_ALL"] = "C"
help_text = subprocess.run([binary, "-h"], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, universal_newlines=True,
                           env=env, timeout=60).stdout
if "Module POSIX" not in help_text:
    print("POSIX backend unavailable; skipping verification exit test")
    sys.exit(77)

with tempfile.TemporaryDirectory(prefix="ior-exit-") as directory:
    root = Path(directory)
    random_run = subprocess.run(
        [binary, "-a", "POSIX", "-w", "-r", "-R", "-l", "random", "-b", "8k",
         "-t", "4k", "-o", str(root / "random")],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True,
        env=env, timeout=60,
    )
    if random_run.returncode != 0:
        raise AssertionError("random packet verification without -G failed\n" + random_run.stdout)

    original = root / "original"
    common = ["-a", "POSIX", "-k", "-b", "257k", "-t", "1k", "-G", "123"]
    subprocess.run([binary, "-w", *common, "-o", str(original)], check=True,
                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                   universal_newlines=True, env=env, timeout=60)

    for count in (0, 1, 2, 127, 128, 255, 256, 257):
        data = root / ("case-%d" % count)
        shutil.copyfile(original, data)
        with data.open("r+b") as stream:
            for index in range(count):
                stream.seek(index * 1024 + 8)
                value = stream.read(1)
                stream.seek(index * 1024 + 8)
                stream.write(bytes([value[0] ^ 1]))
        proc = subprocess.run([binary, "-R", *common, "-o", str(data)],
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              universal_newlines=True, env=env, timeout=60)
        match = re.search(r"Incorrect data on read \((\d+) errors found\)", proc.stdout)
        reported = int(match.group(1)) if match else 0
        expected_status = min(count, 255)
        if reported != count or proc.returncode != expected_status:
            raise AssertionError("corrupt blocks=%d, reported=%d, status=%d, expected=%d\n%s"
                                 % (count, reported, proc.returncode, expected_status,
                                    proc.stdout))
        print("corrupt blocks=%d, reported=%d, status=%d" %
              (count, reported, proc.returncode))

    transfer_size = 4096
    packet = root / "incompressible"
    subprocess.run(
        [binary, "-a", "POSIX", "-w", "-W", "-k", "-l", "incompressible",
         "-G", "123", "-b", str(2 * transfer_size), "-t", str(transfer_size),
         "-o", str(packet)],
        check=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        universal_newlines=True, env=env, timeout=60,
    )
    data = packet.read_bytes()
    if len(data) != 2 * transfer_size:
        raise AssertionError("expected two full incompressible transfers")
    payload = data[8:transfer_size]
    words = {payload[i:i + 8] for i in range(0, len(payload), 8)}
    if len(words) < 2:
        raise AssertionError("incompressible transfer contains one repeated payload word")
    if payload != data[transfer_size + 8:]:
        raise AssertionError("incompressible payload should be reused across transfers")
