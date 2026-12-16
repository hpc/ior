#!/usr/bin/env python3
"""Check --random-permutation selects working permutations for -z -z -z."""

import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile


binary = str(Path(sys.argv[1]).resolve())
env = os.environ.copy()
env["LC_ALL"] = "C"
launcher = shlex.split(env.get("MPIEXEC", "mpiexec"))

help_text = subprocess.run([binary, "-h"], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, universal_newlines=True,
                           timeout=60).stdout
if ("Module POSIX" not in help_text or
        "--random-permutation" not in help_text or
        not launcher or not shutil.which(launcher[0])):
    sys.exit(77)


def run(args):
    return subprocess.run(launcher + ["-n", "2", binary] + args, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          universal_newlines=True, timeout=60)


with tempfile.TemporaryDirectory(prefix="ior-random-perm-", dir=".") as temporary:
    root = Path(temporary).resolve()
    common = ["-a", "POSIX", "-F", "-k", "-b", "8k", "-t", "4k", "-s", "4",
              "-G", "123"]
    cases = [
        ("lfsr", ["--random-permutation=lfsr"]),
        ("keyed", ["--random-permutation=keyed"]),
        ("feistel", ["--random-permutation=feistel"]),
        ("default", []),
        ("directive", ["-O", "randomPermutation=keyed"]),
    ]
    for name, extra in cases:
        path = root / name
        write = run(common + ["-w", "-o", str(path)])
        if write.returncode != 0:
            raise AssertionError("write failed for %s\n%s" % (name, write.stdout))
        read = run(common + ["-r", "-R", "-z", "-z", "-z",
                             "--random-offset-seed=4294967297", "-o", str(path)]
                   + extra)
        if read.returncode != 0:
            raise AssertionError("read failed for %s\n%s" % (name, read.stdout))
        print("random permutation case %s passed" % name)

    bad = run(common + ["-r", "-z", "-z", "-z", "--random-permutation=invalid",
                        "-o", str(root / "bad")])
    if bad.returncode == 0 or "Unknown random permutation" not in bad.stdout:
        raise AssertionError("invalid permutation was not diagnosed\n" + bad.stdout)
    print("invalid random permutation diagnosed")
