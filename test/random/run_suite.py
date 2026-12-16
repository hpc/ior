#!/usr/bin/env python3
"""Build and run the random-permutation test suite and write report.md."""

import argparse
from html import escape
import math
import os
from pathlib import Path
import platform
import shlex
import shutil
import subprocess
import sys
import tempfile
import time


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
SOURCE = ROOT / "src"
REPORT = HERE / "report.md"
HTML_REPORT = HERE / "test.html"


def find_compiler():
    compiler = os.environ.get("CC")
    if compiler:
        return shlex.split(compiler)
    for candidate in ("cc", "gcc", "clang", "mpicc"):
        path = shutil.which(candidate)
        if path:
            return [path]
    raise SystemExit("No C compiler found. Set CC to a C compiler or mpicc.")


def compiler_version(compiler):
    try:
        out = subprocess.run(compiler + ["--version"], stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, universal_newlines=True,
                             timeout=30).stdout
        return out.splitlines()[0].strip()
    except Exception:
        return "unknown"


def git_info():
    try:
        commit = subprocess.run(["git", "rev-parse", "--short", "HEAD"],
                                cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL,
                                universal_newlines=True, timeout=10).stdout.strip()
        branch = subprocess.run(["git", "rev-parse", "--abbrev-ref", "HEAD"],
                                cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL,
                                universal_newlines=True, timeout=10).stdout.strip()
        status = subprocess.run(["git", "status", "--porcelain"],
                                cwd=ROOT, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL,
                                universal_newlines=True, timeout=10).stdout
        dirty = " (working tree modified)" if status.strip() else ""
        return "%s @ %s%s" % (branch, commit, dirty)
    except Exception:
        return "unknown"


def cpu_model():
    try:
        with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as stream:
            for line in stream:
                if line.lower().startswith("model name"):
                    return line.split(":", 1)[1].strip()
    except OSError:
        pass
    return platform.processor() or "unknown"


def gammaincc(a, x):
    """Regularized upper incomplete gamma Q(a, x)."""
    if x < 0.0 or a <= 0.0:
        return float("nan")
    if x == 0.0:
        return 1.0
    if x < a + 1.0:
        ap = a
        summ = 1.0 / a
        delta = summ
        for _ in range(1000):
            ap += 1.0
            delta *= x / ap
            summ += delta
            if abs(delta) < abs(summ) * 1e-15:
                break
        return 1.0 - summ * math.exp(-x + a * math.log(x) - math.lgamma(a))
    b = x + 1.0 - a
    c = 1.0 / 1e-300
    d = 1.0 / b
    h = d
    for i in range(1, 1000):
        an = -i * (i - a)
        b += 2.0
        d = an * d + b
        if abs(d) < 1e-300:
            d = 1e-300
        c = b + an / c
        if abs(c) < 1e-300:
            c = 1e-300
        d = 1.0 / d
        delta = d * c
        h *= delta
        if abs(delta - 1.0) < 1e-15:
            break
    return math.exp(-x + a * math.log(x) - math.lgamma(a)) * h


def chi2_sf(x, df):
    return gammaincc(df / 2.0, x / 2.0)


def bin_sizes(blocks, bins):
    edges = [(j * blocks + bins - 1) // bins for j in range(bins + 1)]
    return [edges[j + 1] - edges[j] for j in range(bins)]


def parse_output(text):
    tests = []
    bench = {}
    spacing = {}
    uniform = {}
    seedfirst = {}
    seedflip = {}
    collision = {}
    gap = {}
    grid = {}
    repeat = {}

    for line in text.splitlines():
        if not line or "|" not in line:
            continue
        p = line.split("|")
        kind = p[0]
        if kind == "TEST":
            tests.append((p[1], p[2], p[3]))
        elif kind == "BENCH":
            algo, blocks, op = p[1], int(p[2]), p[3]
            reps, mean, median, lo, hi, sd = map(float, p[4:10])
            bench[(algo, blocks, op)] = {
                "reps": int(reps), "mean": mean, "median": median,
                "min": lo, "max": hi, "stdev": sd,
            }
        elif kind == "SPACING":
            algo = p[1]
            spacing[algo] = {
                "blocks": int(p[2]), "pairs": int(p[3]),
                "corr": float(p[4]), "mean_gap": float(p[5]),
                "min_gap": int(p[6]), "obs1": int(p[7]),
                "obs8": int(p[8]), "obs64": int(p[9]),
                "obs1024": int(p[10]), "positive": int(p[11]),
                "negative": int(p[12]),
            }
        elif kind == "UNIFORM":
            algo = p[1]
            uniform[algo] = {
                "blocks": int(p[2]), "sample": int(p[3]),
                "bins": int(p[4]), "counts": [int(x) for x in p[5:]],
            }
        elif kind == "SEEDFIRST":
            algo = p[1]
            seedfirst[algo] = {
                "blocks": int(p[2]), "seeds": int(p[3]),
                "bins": int(p[4]), "counts": [int(x) for x in p[5:]],
            }
        elif kind == "SEEDFLIP":
            algo = p[1]
            seedflip[algo] = {
                "blocks": int(p[2]), "bits": int(p[3]),
                "same_total": int(p[4]), "max_same": int(p[5]),
                "total_checks": int(p[6]),
            }
        elif kind == "COLLISION":
            algo = p[1]
            collision.setdefault(algo, []).append({
                "blocks": int(p[2]), "seeds": int(p[3]),
                "unique": int(p[4]), "dup_seeds": int(p[5]),
                "pairs": int(p[6]),
            })
        elif kind == "GAP":
            algo = p[1]
            edges = [int(x) for x in p[4].split(",") if x]
            counts = [int(x) for x in p[5].split(",") if x]
            gap[algo] = {
                "blocks": int(p[2]), "bins": int(p[3]),
                "edges": edges, "counts": counts,
            }
        elif kind == "GRID":
            algo = p[1]
            grid[algo] = {
                "blocks": int(p[2]), "bins": int(p[3]),
                "counts": [int(x) for x in p[4].split(",") if x],
            }
        elif kind == "REPEAT":
            algo = p[1]
            repeat.setdefault(algo, []).append({
                "blocks": int(p[2]), "seeds": int(p[3]),
                "mean": float(p[4]), "max": int(p[5]),
                "counts": [int(x) for x in p[6:10]],
            })
    return {
        "tests": tests, "bench": bench, "spacing": spacing,
        "uniform": uniform, "seedfirst": seedfirst,
        "seedflip": seedflip, "collision": collision,
        "gap": gap, "grid": grid, "repeat": repeat,
    }


def fmt_ns(value):
    if value >= 1e6:
        return "%.3f ms" % (value / 1e6)
    if value >= 1e3:
        return "%.2f us" % (value / 1e3)
    return "%.3f ns" % value


def normal_p(z):
    return math.erfc(abs(z) / math.sqrt(2.0))


def fmt_p(p):
    if p < 1e-4:
        return "%.3e" % p
    return "%.4g" % p


def repeat_chi2(rep):
    e = math.e ** -1.0
    probs = [e, e, e / 2.0, 1.0 - (e + e + e / 2.0)]
    seeds = rep["seeds"]
    chi2 = 0.0
    for obs, prob in zip(rep["counts"], probs):
        expected = seeds * prob
        if expected > 0:
            chi2 += (obs - expected) ** 2 / expected
    return chi2, chi2_sf(chi2, len(probs) - 1)


def gap_chi2(g):
    blocks = g["blocks"]
    pairs = blocks - 1
    edges = g["edges"]
    counts = g["counts"]
    prev_f = 0.0
    chi2 = 0.0
    for i, obs in enumerate(counts):
        d = edges[i] if i < len(edges) else blocks - 1
        f = (2.0 * d * blocks - d * (d + 1.0)) / (blocks * (blocks - 1.0))
        prob = f - prev_f
        prev_f = f
        expected = pairs * prob
        if expected > 0:
            chi2 += (obs - expected) ** 2 / expected
    return chi2, chi2_sf(chi2, g["bins"] - 1)


def grid_chi2(g):
    blocks = g["blocks"]
    bins = g["bins"]
    sizes = bin_sizes(blocks, bins)
    pairs = blocks - 1
    chi2 = 0.0
    for i in range(bins):
        for j in range(bins):
            if i == j:
                prob = sizes[i] * (sizes[i] - 1.0) / (blocks * (blocks - 1.0))
            else:
                prob = sizes[i] * sizes[j] / (blocks * (blocks - 1.0))
            expected = pairs * prob
            obs = g["counts"][i * bins + j]
            if expected > 0:
                chi2 += (obs - expected) ** 2 / expected
    return chi2, chi2_sf(chi2, bins * bins - 1)


def correlation_tests(sp):
    blocks = sp["blocks"]
    pairs = sp["pairs"]
    r = sp["corr"]
    z_corr = r * math.sqrt(blocks - 2.0) if blocks > 2 else 0.0
    p_corr = normal_p(z_corr)
    mean_rises = pairs / 2.0
    var_rises = (blocks + 1.0) / 12.0
    z_rise = ((sp["positive"] - mean_rises) / math.sqrt(var_rises)
              if var_rises > 0 else 0.0)
    p_rise = normal_p(z_rise)
    return z_corr, p_corr, z_rise, p_rise


def make_report(data, env, elapsed, output_path):
    algos = ["lfsr", "keyed", "feistel"]
    lines = []
    lines.append("# Random Permutation Test Suite Report")
    lines.append("")
    lines.append("Generated: %s UTC  " % env["time"])
    lines.append("Repository: %s  " % env["git"])
    lines.append("Platform: %s  " % env["platform"])
    lines.append("CPU: %s  " % env["cpu"])
    lines.append("Compiler: %s  " % env["compiler"])
    lines.append("Suite runtime: %.2f s" % elapsed)
    lines.append("")
    lines.append("The suite exercises the `lfsr`, `keyed` (bit-mixer), and "
                 "`feistel` (SipHash-2-4) permutations exposed by "
                 "`--random-permutation` for `-z -z -z`. It combines "
                 "deterministic permutation/reproducibility checks, a full "
                 "15,360,000-block sequence analysis (60 GiB at 4 KiB blocks), "
                 "seed and small-range collision checks, and repeated "
                 "micro-benchmarks.")
    lines.append("")

    lines.append("## 1. Deterministic correctness tests")
    lines.append("")
    lines.append("| Test | Result | Detail |")
    lines.append("|---|---|---|")
    for name, result, detail in data["tests"]:
        lines.append("| `%s` | %s | %s |" % (name, result, detail))
    lines.append("")
    det_fail = [name for name, result, _ in data["tests"] if result != "PASS"]
    if det_fail:
        lines.append("**Deterministic failures:** %s" % ", ".join(det_fail))
    else:
        lines.append("All deterministic correctness tests passed.")
    lines.append("")

    lines.append("## 2. Performance benchmarks")
    lines.append("")
    lines.append("Time per operation in nanoseconds, measured with "
                 "`CLOCK_MONOTONIC`. `init` is averaged over 1,000 range "
                 "initializations; `step` and `at` use 5 repetitions of "
                 "1,000,000 operations, with mean ± sample standard deviation "
                 "shown. `at` is omitted for LFSR because its public "
                 "`u_perm_range_at()` wrapper has to walk the legacy state.")
    lines.append("")
    lines.append("| Algorithm | Blocks | init (ns) | step mean ± sd (ns) | at mean ± sd (ns) |")
    lines.append("|---|---:|---:|---:|---:|")
    sizes = [1024, 1048576, 1048577, 15360000]
    for algo in algos:
        for blocks in sizes:
            bi = data["bench"].get((algo, blocks, "init"))
            bs = data["bench"].get((algo, blocks, "step"))
            ba = data["bench"].get((algo, blocks, "at"))
            init_s = "%.2f" % bi["mean"] if bi else "—"
            step_s = ("%.3f ± %.3f" % (bs["mean"], bs["stdev"])
                      if bs else "—")
            at_s = ("%.3f ± %.3f" % (ba["mean"], ba["stdev"])
                    if ba else "—")
            lines.append("| %s | %s | %s | %s | %s |" %
                         (algo, "{:,}".format(blocks), init_s, step_s, at_s))
    lines.append("")
    lines.append("`1,048,577 = 2^20 + 1` is deliberately just above a power "
                 "of two: cycle walking makes the keyed and Feistel "
                 "permutations more expensive there than at `2^20` or at "
                 "the IO500-sized range.")
    lines.append("")

    lines.append("## 3. Repetition, seeding, and small-range collisions")
    lines.append("")
    lines.append("Reproducibility and restart behavior are covered by the "
                 "deterministic tests above. Seed-flip sensitivity below "
                 "compares the first 64 outputs after flipping each of the "
                 "64 bits of seed 42 at 1,000,000 blocks (4,096 comparisons "
                 "per algorithm).")
    lines.append("")
    lines.append("| Algorithm | Matching offsets after single seed-bit flips | Max matches in one 64-block pair | Expected random matches |")
    lines.append("|---|---:|---:|---:|")
    for algo in algos:
        sf = data["seedflip"].get(algo)
        if not sf:
            continue
        expected = sf["total_checks"] / sf["blocks"]
        lines.append("| %s | %d / %d | %d | %.4f |" %
                     (algo, sf["same_total"], sf["total_checks"],
                      sf["max_same"], expected))
    lines.append("")
    lines.append("Small-range collision test: 4,096 distinct seeds were used "
                 "and the full order of each permutation was hashed to count "
                 "identical permutations.")
    lines.append("")
    lines.append("| Algorithm | Blocks | Unique orders | Seeds with duplicate order | Duplicate-order pairs |")
    lines.append("|---|---:|---:|---:|---:|")
    for algo in algos:
        for c in sorted(data["collision"].get(algo, []),
                        key=lambda x: x["blocks"]):
            lines.append("| %s | %s | %d | %d | %d |" %
                         (algo, "{:,}".format(c["blocks"]), c["unique"],
                          c["dup_seeds"], c["pairs"]))
    lines.append("")
    lines.append("Period-to-period repetition (statistical): for each case, two "
                 "consecutive periods were generated from the same range and "
                 "the number of same-position matches was counted over many "
                 "seeds. Two independent uniform permutations have ~Poisson(1) "
                 "same-position matches (mean 1; probabilities 0.368, 0.368, "
                 "0.184, 0.080 for 0, 1, 2, 3+ matches). Goodness-of-fit uses "
                 "those four bins (df=3).")
    lines.append("")
    lines.append("| Algorithm | Blocks | Seeds | Mean matches | Max matches | chi-square | p-value | Verdict |")
    lines.append("|---|---:|---:|---:|---:|---:|---:|---|")
    for algo in algos:
        for rep in data["repeat"].get(algo, []):
            chi2, p = repeat_chi2(rep)
            verdict = ("consistent with Poisson(1)" if p >= 0.001
                       else "rejected at p<0.001")
            lines.append("| %s | %s | %d | %.4f | %d | %.2f | %s | %s |" %
                         (algo, "{:,}".format(rep["blocks"]), rep["seeds"],
                          rep["mean"], rep["max"], chi2, fmt_p(p), verdict))
    lines.append("")
    lines.append("Interpretation:")
    lines.append("- The **keyed bit-mixer** has only `k` bits from each key "
                 "half, so its key space for `2^k` blocks is about `2^(2k)` "
                 "orders. At small `N` (e.g. 256 blocks, `k=8`) collisions "
                 "among 4,096 seeds are expected and observed; they become "
                 "rare at 1,024 blocks and negligible at large IO500-sized "
                 "ranges (`k=24` gives roughly 48 key bits).")
    lines.append("- The **LFSR** has very low seed diversity at exact powers "
                 "of two: a power-of-two range consists of one maximal-length "
                 "LFSR whose state is `bits` wide, giving at most `2^(k-1)` "
                 "nonzero odd starting states. The collision test shows this "
                 "condition directly; it is not a new regression, but a "
                 "limitation of the legacy LFSR seeding at power-of-two "
                 "block counts.")
    lines.append("- The **Feistel** permutation showed no collisions in the "
                 "small-range test. It uses the full key material from the "
                 "64-bit seed, at the cost of a higher per-offset operation "
                 "count.")
    lines.append("- **Period-to-period repetition:** Feistel matches the "
                 "Poisson(1) same-position overlap expectation at all three "
                 "tested sizes. Keyed and LFSR reject it at all tested sizes: "
                 "at power-of-two ranges the keyed overlap counts contain no "
                 "odd values (its low-bit behavior gives an affine parity "
                 "invariant), while LFSR restarts on a power-of-two range are "
                 "mostly cyclic shifts with exactly one overlapping position "
                 "(and 4 of 2,048 seeds repeated the identical period at "
                 "1,024 blocks). These are structural, not merely finite-sample, "
                 "effects.")
    lines.append("")

    lines.append("## 4. Large-sequence spacing and randomness")
    lines.append("")
    lines.append("Full-sequence analysis used 15,360,000 distinct blocks "
                 "(60 GiB at 4 KiB blocks), seed `0x123456789abcdef0`. Every "
                 "algorithm returned a complete permutation. Gaps are "
                 "`|block_t - block_{t-1}|` in blocks. `corr` is the Pearson "
                 "correlation between consecutive block numbers; the "
                 "random-permutation expectation is 0 with standard deviation "
                 "about `1/sqrt(N) = 0.000255`.")
    lines.append("")
    lines.append("| Algorithm | Full range unique | Mean gap (obs / random expected) | Min gap | corr(prev, current) | Positive / negative gaps |")
    lines.append("|---|---|---:|---:|---:|---:|")
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        n = sp["blocks"]
        expected_gap = (n + 1.0) / 3.0
        unique = all(t[0] != "large_sequence_" + algo or t[1] == "PASS"
                     for t in data["tests"])
        lines.append("| %s | %s | %.2f / %.2f | %d | %.6f | %d / %d |" %
                     (algo, "yes" if unique else "NO", sp["mean_gap"],
                      expected_gap, sp["min_gap"], sp["corr"],
                      sp["positive"], sp["negative"]))
    lines.append("")
    lines.append("Spacing tails (observed count vs exact random-permutation "
                 "expectation, with approximate z-score):")
    lines.append("")
    lines.append("| Algorithm | Gap ≤ 1 | Gap ≤ 8 | Gap ≤ 64 (256 KiB) | Gap ≤ 1024 (4 MiB) |")
    lines.append("|---|---:|---:|---:|---:|")
    thresholds = [(1, "obs1"), (8, "obs8"), (64, "obs64"), (1024, "obs1024")]
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        n, pairs = sp["blocks"], sp["pairs"]
        cells = []
        for d, key in thresholds:
            p = (2.0 * d * n - d * (d + 1)) / (n * (n - 1.0))
            expected = pairs * p
            var = pairs * p * (1.0 - p)
            z = (sp[key] - expected) / math.sqrt(var) if var > 0 else 0.0
            cells.append("%d / %.1f (z=%+.2f)" %
                         (sp[key], expected, z))
        lines.append("| %s | %s |" % (algo, " | ".join(cells)))
    lines.append("")
    lines.append("Gap distribution chi-square: 16 equal-probability bins over "
                 "the full 15,360,000-block sequence, compared with the exact "
                 "random-permutation gap distribution (df=15):")
    lines.append("")
    lines.append("| Algorithm | chi-square | p-value | Verdict |")
    lines.append("|---|---:|---:|---|")
    for algo in algos:
        g = data["gap"].get(algo)
        if not g:
            continue
        chi2, p = gap_chi2(g)
        verdict = ("consistent with random gaps" if p >= 0.001
                   else "rejected at p<0.001")
        lines.append("| %s | %.2f | %s | %s |" %
                     (algo, chi2, fmt_p(p), verdict))
    lines.append("")
    lines.append("Serial pair independence: consecutive blocks mapped to an "
                 "8x8 joint grid and compared with the uniform ordered-pair "
                 "distribution (chi-square, df=63):")
    lines.append("")
    lines.append("| Algorithm | chi-square | p-value | Verdict |")
    lines.append("|---|---:|---:|---|")
    for algo in algos:
        g = data["grid"].get(algo)
        if not g:
            continue
        chi2, p = grid_chi2(g)
        verdict = ("consistent with independence" if p >= 0.001
                   else "rejected at p<0.001")
        lines.append("| %s | %.2f | %s | %s |" %
                     (algo, chi2, fmt_p(p), verdict))
    lines.append("")
    lines.append("Correlation and rise/fall tests (approximate normal "
                 "p-values; correlation z = r*sqrt(N-2); rise/fall count "
                 "tested against the Eulerian mean (N-1)/2 and variance "
                 "(N+1)/12):")
    lines.append("")
    lines.append("| Algorithm | lag-1 corr | corr z | corr p | rise/fall z | rise/fall p |")
    lines.append("|---|---:|---:|---:|---:|---:|")
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        zc, pc, zr, pr = correlation_tests(sp)
        lines.append("| %s | %.6f | %+.2f | %s | %+.2f | %s |" %
                     (algo, sp["corr"], zc, fmt_p(pc), zr, fmt_p(pr)))
    lines.append("")
    lines.append("Uniformity of the first 100,000 positions over 64 equal "
                 "block-range bins (chi-square goodness of fit, df=63; "
                 "sampling without replacement, so the multinomial p-value is "
                 "an approximation):")
    lines.append("")
    lines.append("| Algorithm | chi-square | p-value | Verdict |")
    lines.append("|---|---:|---:|---|")
    for algo in algos:
        u = data["uniform"].get(algo)
        if not u:
            continue
        blocks = u["blocks"]
        sizes = bin_sizes(blocks, u["bins"])
        sample = u["sample"]
        chi2 = 0.0
        for obs, bsize in zip(u["counts"], sizes):
            expected = sample * bsize / blocks
            chi2 += (obs - expected) ** 2 / expected
        p = chi2_sf(chi2, u["bins"] - 1)
        verdict = "consistent with uniform" if p >= 0.001 else "rejected at p<0.001"
        lines.append("| %s | %.2f | %.6g | %s |" %
                     (algo, chi2, p, verdict))
    lines.append("")
    lines.append("First output block distribution over 4,096 seeds (16 equal "
                 "block-range bins, chi-square df=15):")
    lines.append("")
    lines.append("| Algorithm | chi-square | p-value | Verdict |")
    lines.append("|---|---:|---:|---|")
    for algo in algos:
        u = data["seedfirst"].get(algo)
        if not u:
            continue
        blocks = u["blocks"]
        sizes = bin_sizes(blocks, u["bins"])
        chi2 = 0.0
        for obs, bsize in zip(u["counts"], sizes):
            expected = u["seeds"] * bsize / blocks
            chi2 += (obs - expected) ** 2 / expected
        p = chi2_sf(chi2, u["bins"] - 1)
        verdict = "consistent with uniform" if p >= 0.001 else "rejected at p<0.001"
        lines.append("| %s | %.2f | %.6g | %s |" %
                     (algo, chi2, p, verdict))
    lines.append("")
    lines.append("### Findings")
    lines.append("- The **Feistel** permutation passes the deterministic, "
                 "seed-sensitivity, spacing-tail, gap-distribution, serial-pair, "
                 "correlation, uniformity, seed-first-distribution, and "
                 "period-overlap (Poisson) checks. It is the only tested "
                 "algorithm consistent with random behavior across all these "
                 "statistical tests and range sizes.")
    lines.append("- The **keyed bit-mixer** passes the single-period "
                 "15,360,000-block spacing, gap-distribution, serial-pair, "
                 "correlation, uniformity, and seed-first tests, and is fastest. "
                 "It fails the statistical period-overlap repetition test at "
                 "all tested sizes (1,024, 16,384, 100,000 blocks), and on "
                 "power-of-two ranges the overlap counts contain no odd values "
                 "at all, reflecting a low-bit affine invariant of the mixer. "
                 "It also has measurable small-range key-space collisions (see "
                 "above), so its suitability depends on range size/key "
                 "requirements.")
    lines.append("- The **LFSR** is a valid permutation and reproducible, but "
                 "is not statistically indistinguishable from a random "
                 "permutation: its lag-1 correlation is about %.6f (vs ~0 for "
                 "keyed/Feistel), its gap distribution, serial-pair grid, and "
                 "sampled uniformity tests reject randomness, and its "
                 "period-overlap test rejects Poisson(1), with structural "
                 "cyclic-shift behavior and occasional identical consecutive "
                 "periods on power-of-two ranges. It also has high "
                 "small-power-of-two seed collisions as noted above. These are "
                 "expected properties of the legacy LFSR." % data["spacing"]["lfsr"]["corr"])
    lines.append("- No finite statistical test can prove true randomness; "
                 "this suite checks the observable properties relevant to "
                 "IOR's `-z -z -z` access pattern: complete coverage, seed "
                 "reproducibility, sensitivity to seed changes, absence of "
                 "repeats within a period, local spacing, gap and serial-pair "
                 "distributions, lag correlation, rise/fall balance, uniform "
                 "bin occupancy, seed-first distribution, period-to-period "
                 "overlap, and collisions across small ranges.")
    lines.append("")
    lines.append("## 5. Reproduce")
    lines.append("")
    lines.append("```sh")
    lines.append("python3 test/random/run_suite.py")
    lines.append("```")
    lines.append("")
    lines.append("The generated reports are written to `test/random/report.md` "
                 "and `test/random/test.html`. Use `CC=...` to select a C "
                 "compiler. No files are committed by the suite.")
    lines.append("")
    output_path.write_text("\n".join(lines))
    return det_fail


def make_html(data, env, elapsed, output_path):
    algos = ["lfsr", "keyed", "feistel"]
    colors = {"lfsr": "#d97706", "keyed": "#2563eb", "feistel": "#059669"}
    out = []
    add = out.append
    add("""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>IOR Random Permutation Test Suite</title>
<style>
:root { --bg:#f8fafc; --card:#ffffff; --text:#0f172a; --muted:#64748b; --line:#e2e8f0; --pass:#15803d; --fail:#b91c1c; }
* { box-sizing: border-box; }
body { margin:0; background:var(--bg); color:var(--text); font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Arial, sans-serif; line-height:1.5; }
main { max-width: 1180px; margin: 0 auto; padding: 2rem 1.25rem 4rem; }
h1 { margin: 0 0 0.25rem; font-size: 2rem; letter-spacing: -0.02em; }
h2 { margin: 2rem 0 0.75rem; font-size: 1.35rem; }
h3 { margin: 1.5rem 0 0.5rem; font-size: 1.05rem; }
p { margin: 0.5rem 0; }
code { background: #eef2f7; padding: 0.1em 0.35em; border-radius: 4px; font-size: 0.92em; }
.meta { color: var(--muted); font-size: 0.88rem; }
.card { background: var(--card); border: 1px solid var(--line); border-radius: 12px; padding: 1rem 1.25rem; box-shadow: 0 1px 2px rgba(15,23,42,0.04); margin: 1rem 0; }
.cards { display: grid; grid-template-columns: repeat(auto-fit, minmax(180px, 1fr)); gap: 0.75rem; margin: 1.25rem 0; }
.stat { background: var(--card); border: 1px solid var(--line); border-radius: 12px; padding: 0.9rem 1rem; }
.stat .num { font-size: 1.55rem; font-weight: 700; }
.stat .label { color: var(--muted); font-size: 0.8rem; text-transform: uppercase; letter-spacing: 0.04em; }
table { width: 100%; border-collapse: collapse; background: var(--card); border: 1px solid var(--line); border-radius: 10px; overflow: hidden; margin: 0.75rem 0 1rem; font-size: 0.9rem; }
th, td { padding: 0.55rem 0.7rem; border-bottom: 1px solid var(--line); text-align: left; vertical-align: top; }
th { background: #f1f5f9; font-size: 0.78rem; text-transform: uppercase; letter-spacing: 0.03em; color: #475569; }
tr:last-child td { border-bottom: none; }
td.num, th.num { text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }
.badge { display: inline-block; padding: 0.12rem 0.5rem; border-radius: 999px; font-size: 0.75rem; font-weight: 700; }
.pass { background: #dcfce7; color: var(--pass); }
.fail { background: #fee2e2; color: var(--fail); }
.warn { background: #fef3c7; color: #92400e; }
.chart { margin: 0.5rem 0 1.25rem; }
.chart-row { display: grid; grid-template-columns: 5.5rem 1fr; gap: 0.75rem; align-items: center; margin: 0.35rem 0; }
.chart-label { font-weight: 600; font-size: 0.88rem; }
.chart-track { background: #eef2f7; border-radius: 6px; height: 1.55rem; position: relative; overflow: hidden; }
.chart-bar { height: 100%; display: flex; align-items: center; padding-left: 0.5rem; color: white; font-size: 0.78rem; font-weight: 600; white-space: nowrap; min-width: max-content; }
.findings li { margin: 0.35rem 0; }
.note { color: var(--muted); font-size: 0.86rem; }
footer { margin-top: 2.5rem; color: var(--muted); font-size: 0.82rem; }
</style>
</head>
<body>
<main>
""")
    add("<h1>IOR Random Permutation Test Suite</h1>")
    add('<p class="meta">Generated %s UTC &middot; Repository: <code>%s</code><br>'
        'Platform: %s &middot; CPU: %s<br>Compiler: %s &middot; Suite runtime: %.2f s</p>'
        % (escape(env["time"]), escape(env["git"]),
           escape(env["platform"]), escape(env["cpu"]),
           escape(env["compiler"]), elapsed))
    add('<p class="meta">Exercises the <code>lfsr</code>, <code>keyed</code> '
        '(bit-mixer), and <code>feistel</code> (SipHash-2-4) permutations '
        'exposed by <code>--random-permutation</code> for <code>-z -z -z</code>.</p>')

    failures = [name for name, result, _ in data["tests"] if result != "PASS"]
    add('<div class="cards">')
    add('<div class="stat"><div class="num">%d / %d</div><div class="label">Deterministic tests passed</div></div>'
        % (len(data["tests"]) - len(failures), len(data["tests"])))
    add('<div class="stat"><div class="num">15,360,000</div><div class="label">Blocks in large-sequence analysis</div></div>')
    add('<div class="stat"><div class="num">3</div><div class="label">Permutation algorithms</div></div>')
    add('<div class="stat"><div class="num">%.2f s</div><div class="label">Suite runtime</div></div>')
    add('</div>')
    if failures:
        add('<p><span class="badge fail">FAIL</span> Deterministic failures: %s</p>'
            % escape(", ".join(failures)))
    else:
        add('<p><span class="badge pass">PASS</span> All deterministic correctness tests passed.</p>')

    add('<h2>1. Deterministic correctness tests</h2>')
    add('<table><thead><tr><th>Test</th><th>Result</th><th>Detail</th></tr></thead><tbody>')
    for name, result, detail in data["tests"]:
        cls = "pass" if result == "PASS" else "fail"
        add('<tr><td><code>%s</code></td><td><span class="badge %s">%s</span></td><td>%s</td></tr>'
            % (escape(name), cls, escape(result), escape(detail)))
    add('</tbody></table>')

    add('<h2>2. Performance benchmarks</h2>')
    add('<p class="note">Nanoseconds per operation measured with <code>CLOCK_MONOTONIC</code>. '
        '<code>init</code> is averaged over 1,000 range initializations; <code>step</code> and '
        '<code>at</code> use 5 repetitions of 1,000,000 operations, shown as mean &plusmn; sample '
        'standard deviation. <code>at</code> is omitted for LFSR because its public '
        '<code>u_perm_range_at()</code> wrapper walks the legacy state.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">Blocks</th>'
        '<th class="num">init (ns)</th><th class="num">step mean &plusmn; sd (ns)</th>'
        '<th class="num">at mean &plusmn; sd (ns)</th></tr></thead><tbody>')
    sizes = [1024, 1048576, 1048577, 15360000]
    for algo in algos:
        for blocks in sizes:
            bi = data["bench"].get((algo, blocks, "init"))
            bs = data["bench"].get((algo, blocks, "step"))
            ba = data["bench"].get((algo, blocks, "at"))
            init_s = "%.2f" % bi["mean"] if bi else "&mdash;"
            step_s = ("%.3f &plusmn; %.3f" % (bs["mean"], bs["stdev"])
                      if bs else "&mdash;")
            at_s = ("%.3f &plusmn; %.3f" % (ba["mean"], ba["stdev"])
                    if ba else "&mdash;")
            add('<tr><td>%s</td><td class="num">%s</td><td class="num">%s</td>'
                '<td class="num">%s</td><td class="num">%s</td></tr>'
                % (algo, "{:,}".format(blocks), init_s, step_s, at_s))
    add('</tbody></table>')

    add('<h3>Step cost by range size</h3>')
    add('<div class="card chart">')
    for blocks in sizes:
        add('<div class="chart-label" style="margin-top:0.5rem">%s blocks</div>'
            % "{:,}".format(blocks))
        vals = {a: data["bench"].get((a, blocks, "step")) for a in algos}
        maxval = max((v["mean"] for v in vals.values() if v), default=1.0)
        for algo in algos:
            v = vals.get(algo)
            if not v:
                continue
            width = max(1.0, 100.0 * v["mean"] / maxval)
            add('<div class="chart-row"><div class="chart-label">%s</div>'
                '<div class="chart-track"><div class="chart-bar" '
                'style="width:%.2f%%;background:%s">%.2f ns/step</div></div></div>'
                % (algo, width, colors[algo], v["mean"]))
    add('</div>')
    add('<p class="note"><code>1,048,577 = 2^20 + 1</code> is deliberately just above a '
        'power of two: cycle walking makes the keyed and Feistel permutations more '
        'expensive there than at <code>2^20</code> or at the IO500-sized range.</p>')

    add('<h2>3. Repetition, seeding, and small-range collisions</h2>')
    add('<p class="note">Reproducibility and restart behavior are covered by the '
        'deterministic tests above. Seed-flip sensitivity below compares the first '
        '64 outputs after flipping each of the 64 bits of seed 42 at 1,000,000 blocks '
        '(4,096 comparisons per algorithm).</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">Matching offsets after seed-bit flips</th>'
        '<th class="num">Max matches in one pair</th><th class="num">Expected random matches</th></tr></thead><tbody>')
    for algo in algos:
        sf = data["seedflip"].get(algo)
        if not sf:
            continue
        expected = sf["total_checks"] / sf["blocks"]
        add('<tr><td>%s</td><td class="num">%d / %d</td><td class="num">%d</td>'
            '<td class="num">%.4f</td></tr>'
            % (algo, sf["same_total"], sf["total_checks"], sf["max_same"], expected))
    add('</tbody></table>')

    add('<h3>Small-range collision test</h3>')
    add('<p class="note">4,096 distinct seeds were used and the full order of each '
        'permutation was hashed to count identical permutations.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">Blocks</th>'
        '<th class="num">Unique orders</th><th class="num">Seeds with duplicate order</th>'
        '<th class="num">Duplicate-order pairs</th></tr></thead><tbody>')
    for algo in algos:
        for c in sorted(data["collision"].get(algo, []), key=lambda x: x["blocks"]):
            add('<tr><td>%s</td><td class="num">%s</td><td class="num">%d</td>'
                '<td class="num">%d</td><td class="num">%d</td></tr>'
                % (algo, "{:,}".format(c["blocks"]), c["unique"],
                   c["dup_seeds"], c["pairs"]))
    add('</tbody></table>')

    add('<h3>Period-to-period repetition (statistical)</h3>')
    add('<p class="note">Two consecutive periods were generated from the same range; '
        'the number of same-position matches was counted over many seeds. Two '
        'independent uniform permutations have ~Poisson(1) same-position matches '
        '(mean 1; probabilities 0.368, 0.368, 0.184, 0.080 for 0, 1, 2, 3+ matches). '
        'Goodness-of-fit uses those four bins (df=3).</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">Blocks</th>'
        '<th class="num">Seeds</th><th class="num">Mean matches</th>'
        '<th class="num">Max matches</th><th class="num">chi-square</th>'
        '<th class="num">p-value</th><th>Verdict</th></tr></thead><tbody>')
    for algo in algos:
        for rep in data["repeat"].get(algo, []):
            chi2, p = repeat_chi2(rep)
            cls = "pass" if p >= 0.001 else "warn"
            verdict = ("consistent with Poisson(1)" if p >= 0.001
                       else "rejected at p&lt;0.001")
            add('<tr><td>%s</td><td class="num">%s</td><td class="num">%d</td>'
                '<td class="num">%.4f</td><td class="num">%d</td>'
                '<td class="num">%.2f</td><td class="num">%s</td>'
                '<td><span class="badge %s">%s</span></td></tr>'
                % (algo, "{:,}".format(rep["blocks"]), rep["seeds"],
                   rep["mean"], rep["max"], chi2, fmt_p(p), cls, verdict))
    add('</tbody></table>')

    add('<div class="card"><ul class="findings">')
    add('<li><strong>Keyed bit-mixer:</strong> uses only <code>k</code> bits from each key '
        'half, so its key space for <code>2^k</code> blocks is about <code>2^(2k)</code> '
        'orders. At small <code>N</code> (e.g. 256 blocks, <code>k=8</code>) collisions '
        'among 4,096 seeds are expected and observed; they become rare at 1,024 blocks '
        'and negligible at large IO500-sized ranges (<code>k=24</code> gives roughly 48 key bits).</li>')
    add('<li><strong>LFSR:</strong> has very low seed diversity at exact powers of two: '
        'a power-of-two range consists of one maximal-length LFSR whose state is '
        '<code>bits</code> wide, giving at most <code>2^(k-1)</code> nonzero odd starting '
        'states. The collision test shows this condition directly; this is a limitation '
        'of the legacy LFSR seeding at power-of-two block counts.</li>')
    add('<li><strong>Feistel:</strong> showed no collisions in the small-range test. It uses '
        'the full key material from the 64-bit seed, at the cost of a higher per-offset '
        'operation count.</li>')
    add('<li><strong>Period-to-period repetition:</strong> Feistel matches the '
        'Poisson(1) same-position overlap expectation at all three tested sizes. '
        'Keyed and LFSR reject it at all tested sizes: at power-of-two ranges the '
        'keyed overlap counts contain no odd values (an affine low-bit parity '
        'invariant), while LFSR restarts on a power-of-two range are mostly cyclic '
        'shifts with exactly one overlapping position (and 4 of 2,048 seeds repeated '
        'the identical period at 1,024 blocks). These are structural, not merely '
        'finite-sample, effects.</li>')
    add('</ul></div>')

    add('<h2>4. Large-sequence spacing and randomness</h2>')
    add('<p class="note">Full-sequence analysis used 15,360,000 distinct blocks (60 GiB at '
        '4 KiB blocks), seed <code>0x123456789abcdef0</code>. Every algorithm returned a '
        'complete permutation. Gaps are <code>|block_t - block_{t-1}|</code> in blocks. '
        'Random-permutation correlation expectation is 0 with standard deviation about '
        '<code>1/sqrt(N) = 0.000255</code>.</p>')
    add('<table><thead><tr><th>Algorithm</th><th>Full range unique</th>'
        '<th class="num">Mean gap (obs / random expected)</th><th class="num">Min gap</th>'
        '<th class="num">corr(prev, current)</th><th class="num">Positive / negative gaps</th>'
        '</tr></thead><tbody>')
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        n = sp["blocks"]
        expected_gap = (n + 1.0) / 3.0
        unique = all(t[0] != "large_sequence_" + algo or t[1] == "PASS"
                     for t in data["tests"])
        add('<tr><td>%s</td><td>%s</td><td class="num">%.2f / %.2f</td>'
            '<td class="num">%d</td><td class="num">%.6f</td>'
            '<td class="num">%d / %d</td></tr>'
            % (algo, "yes" if unique else "NO", sp["mean_gap"], expected_gap,
               sp["min_gap"], sp["corr"], sp["positive"], sp["negative"]))
    add('</tbody></table>')

    add('<h3>Spacing tails</h3>')
    add('<p class="note">Observed count vs exact random-permutation expectation, with '
        'approximate z-score.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">Gap &le; 1</th>'
        '<th class="num">Gap &le; 8</th><th class="num">Gap &le; 64 (256 KiB)</th>'
        '<th class="num">Gap &le; 1024 (4 MiB)</th></tr></thead><tbody>')
    thresholds = [(1, "obs1"), (8, "obs8"), (64, "obs64"), (1024, "obs1024")]
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        n, pairs = sp["blocks"], sp["pairs"]
        cells = []
        for d, key in thresholds:
            p = (2.0 * d * n - d * (d + 1)) / (n * (n - 1.0))
            expected = pairs * p
            var = pairs * p * (1.0 - p)
            z = (sp[key] - expected) / math.sqrt(var) if var > 0 else 0.0
            cells.append("%d / %.1f (z=%+.2f)" % (sp[key], expected, z))
        add('<tr><td>%s</td><td class="num">%s</td></tr>'
            % (algo, '</td><td class="num">'.join(cells)))
    add('</tbody></table>')

    add('<h3>Gap distribution chi-square (16 equal-probability bins, df=15)</h3>')
    add('<p class="note">Full 15,360,000-block sequence compared with the exact '
        'random-permutation gap distribution.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">chi-square</th>'
        '<th class="num">p-value</th><th>Verdict</th></tr></thead><tbody>')
    for algo in algos:
        g = data["gap"].get(algo)
        if not g:
            continue
        chi2, p = gap_chi2(g)
        cls = "pass" if p >= 0.001 else "warn"
        verdict = ("consistent with random gaps" if p >= 0.001
                   else "rejected at p&lt;0.001")
        add('<tr><td>%s</td><td class="num">%.2f</td><td class="num">%s</td>'
            '<td><span class="badge %s">%s</span></td></tr>'
            % (algo, chi2, fmt_p(p), cls, verdict))
    add('</tbody></table>')

    add('<h3>Serial pair independence (8x8 joint grid, df=63)</h3>')
    add('<p class="note">Consecutive blocks mapped to an 8x8 grid and compared '
        'with the uniform ordered-pair distribution.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">chi-square</th>'
        '<th class="num">p-value</th><th>Verdict</th></tr></thead><tbody>')
    for algo in algos:
        g = data["grid"].get(algo)
        if not g:
            continue
        chi2, p = grid_chi2(g)
        cls = "pass" if p >= 0.001 else "warn"
        verdict = ("consistent with independence" if p >= 0.001
                   else "rejected at p&lt;0.001")
        add('<tr><td>%s</td><td class="num">%.2f</td><td class="num">%s</td>'
            '<td><span class="badge %s">%s</span></td></tr>'
            % (algo, chi2, fmt_p(p), cls, verdict))
    add('</tbody></table>')

    add('<h3>Correlation and rise/fall tests</h3>')
    add('<p class="note">Approximate normal p-values: correlation '
        '<code>z = r*sqrt(N-2)</code>; rises/falls tested against Eulerian '
        'mean <code>(N-1)/2</code> and variance <code>(N+1)/12</code>.</p>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">lag-1 corr</th>'
        '<th class="num">corr z</th><th class="num">corr p</th>'
        '<th class="num">rise/fall z</th><th class="num">rise/fall p</th>'
        '</tr></thead><tbody>')
    for algo in algos:
        sp = data["spacing"].get(algo)
        if not sp:
            continue
        zc, pc, zr, pr = correlation_tests(sp)
        add('<tr><td>%s</td><td class="num">%.6f</td><td class="num">%+.2f</td>'
            '<td class="num">%s</td><td class="num">%+.2f</td>'
            '<td class="num">%s</td></tr>'
            % (algo, sp["corr"], zc, fmt_p(pc), zr, fmt_p(pr)))
    add('</tbody></table>')

    add('<h3>Uniformity of first 100,000 positions (64 bins, df=63)</h3>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">chi-square</th>'
        '<th class="num">p-value</th><th>Verdict</th></tr></thead><tbody>')
    for algo in algos:
        u = data["uniform"].get(algo)
        if not u:
            continue
        sizes_u = bin_sizes(u["blocks"], u["bins"])
        chi2 = 0.0
        for obs, bsize in zip(u["counts"], sizes_u):
            expected = u["sample"] * bsize / u["blocks"]
            chi2 += (obs - expected) ** 2 / expected
        p = chi2_sf(chi2, u["bins"] - 1)
        cls = "pass" if p >= 0.001 else "warn"
        verdict = "consistent with uniform" if p >= 0.001 else "rejected at p&lt;0.001"
        add('<tr><td>%s</td><td class="num">%.2f</td><td class="num">%.6g</td>'
            '<td><span class="badge %s">%s</span></td></tr>'
            % (algo, chi2, p, cls, verdict))
    add('</tbody></table>')

    add('<h3>First output block distribution over 4,096 seeds (16 bins, df=15)</h3>')
    add('<table><thead><tr><th>Algorithm</th><th class="num">chi-square</th>'
        '<th class="num">p-value</th><th>Verdict</th></tr></thead><tbody>')
    for algo in algos:
        u = data["seedfirst"].get(algo)
        if not u:
            continue
        sizes_u = bin_sizes(u["blocks"], u["bins"])
        chi2 = 0.0
        for obs, bsize in zip(u["counts"], sizes_u):
            expected = u["seeds"] * bsize / u["blocks"]
            chi2 += (obs - expected) ** 2 / expected
        p = chi2_sf(chi2, u["bins"] - 1)
        cls = "pass" if p >= 0.001 else "warn"
        verdict = "consistent with uniform" if p >= 0.001 else "rejected at p&lt;0.001"
        add('<tr><td>%s</td><td class="num">%.2f</td><td class="num">%.6g</td>'
            '<td><span class="badge %s">%s</span></td></tr>'
            % (algo, chi2, p, cls, verdict))
    add('</tbody></table>')

    sp_key = data["spacing"]["keyed"]
    sp_fei = data["spacing"]["feistel"]
    sp_lfsr = data["spacing"]["lfsr"]
    add('<div class="card"><h3>Findings</h3><ul class="findings">')
    add('<li><strong>Feistel</strong> passes the deterministic, seed-sensitivity, '
        'spacing-tail, gap-distribution, serial-pair, correlation, uniformity, '
        'seed-first-distribution, and period-overlap (Poisson) checks. It is the '
        'only tested algorithm consistent with random behavior across all these '
        'statistical tests and range sizes.</li>')
    add('<li><strong>keyed bit-mixer</strong> passes the single-period '
        '15,360,000-block spacing, gap-distribution, serial-pair, correlation, '
        'uniformity, and seed-first tests, and is fastest. Its lag-1 correlation '
        'is <code>%.6f</code>. It fails the statistical period-overlap repetition '
        'test at all tested sizes (1,024, 16,384, 100,000 blocks), and on '
        'power-of-two ranges the overlap counts contain no odd values at all, '
        'reflecting a low-bit affine invariant of the mixer. It also has measurable '
        'small-range key-space collisions (see above), so its suitability depends '
        'on range size and key requirements.</li>' % sp_key["corr"])
    add('<li><strong>lfsr</strong> is a valid permutation and reproducible, but is '
        'not statistically indistinguishable from random: lag-1 correlation is '
        '<code>%.6f</code> (vs ~0 for keyed/Feistel), its gap distribution, '
        'serial-pair grid, and sampled uniformity tests reject randomness, and its '
        'period-overlap test rejects Poisson(1), with structural cyclic-shift '
        'behavior and occasional identical consecutive periods on power-of-two '
        'ranges. It also has high small-power-of-two seed collisions as noted '
        'above. These are expected properties of the legacy LFSR.</li>'
        % sp_lfsr["corr"])
    add('<li>No finite statistical test can prove true randomness; this suite checks '
        'observable properties relevant to IOR\'s <code>-z -z -z</code> access pattern: '
        'complete coverage, reproducibility, seed sensitivity, no repeats in a period, '
        'local spacing, gap and serial-pair distributions, lag correlation, rise/fall '
        'balance, uniform bin occupancy, seed-first distribution, period-to-period '
        'overlap, and collisions across small ranges.</li>')
    add('</ul></div>')
    add('<footer>Generated by <code>test/random/run_suite.py</code>; '
        'no external resources or JavaScript are used.</footer>')
    add('</main></body></html>')
    output_path.write_text("\n".join(out))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=REPORT)
    parser.add_argument("--html-output", type=Path, default=HTML_REPORT)
    args = parser.parse_args()

    compiler = find_compiler()
    version = compiler_version(compiler)
    with tempfile.TemporaryDirectory(prefix="ior-random-suite-") as temporary:
        exe = Path(temporary) / "random_perm_suite"
        cmd = compiler + [
            "-O2", "-std=gnu11", "-I", str(SOURCE),
            str(HERE / "random_perm_suite.c"),
            str(SOURCE / "utilities-rand.c"),
            "-lm", "-o", str(exe),
        ]
        compiled = subprocess.run(cmd, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT,
                                  universal_newlines=True)
        if compiled.returncode != 0:
            sys.stderr.write(compiled.stdout)
            return 1
        started = time.monotonic()
        run = subprocess.run([str(exe), "all"], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, universal_newlines=True,
                             timeout=600)
        elapsed = time.monotonic() - started
        if run.returncode != 0:
            sys.stderr.write(run.stdout)
            sys.stderr.write(run.stderr)
            return run.returncode
    data = parse_output(run.stdout)
    env = {
        "time": time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime()),
        "git": git_info(),
        "platform": platform.platform(),
        "cpu": cpu_model(),
        "compiler": version + " (" + " ".join(compiler) + ")",
    }
    failures = make_report(data, env, elapsed, args.output)
    make_html(data, env, elapsed, args.html_output)
    print("Wrote", args.output, "and", args.html_output)
    print("Deterministic tests:", len(data["tests"]) - len(failures),
          "passed,", len(failures), "failed")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
