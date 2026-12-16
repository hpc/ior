# Random Permutation Test Suite Report

Generated: 2026-12-16 18:58:20 UTC  
Repository: random-permutations @ 1fefeaa (working tree modified)  
Platform: Linux-7.0.0-48-generic-x86_64-with-glibc2.43  
CPU: AMD Ryzen 9 7900X3D 12-Core Processor  
Compiler: x86_64-conda-linux-gnu-cc (conda-forge gcc 16.2.0-8) 16.2.0 (/tmp/opencode/ior-env/bin/mpicc)  
Suite runtime: 15.04 s

The suite exercises the `lfsr`, `keyed` (bit-mixer), and `feistel` (SipHash-2-4) permutations exposed by `--random-permutation` for `-z -z -z`. It combines deterministic permutation/reproducibility checks, a full 15,360,000-block sequence analysis (60 GiB at 4 KiB blocks), seed and small-range collision checks, and repeated micro-benchmarks.

## 1. Deterministic correctness tests

| Test | Result | Detail |
|---|---|---|
| `empty_range_lfsr` | PASS | empty range returns UINT64_MAX |
| `permutation_lfsr` | PASS | all blocks once and restartable |
| `reproducibility_lfsr` | PASS | same seed gives same first 1000 offsets |
| `restart_lfsr` | PASS | next period is a new permutation, same-position overlap=1 |
| `empty_range_keyed` | PASS | empty range returns UINT64_MAX |
| `permutation_keyed` | PASS | all blocks once and restartable |
| `reproducibility_keyed` | PASS | same seed gives same first 1000 offsets |
| `restart_keyed` | PASS | next period is a new permutation, same-position overlap=0 |
| `empty_range_feistel` | PASS | empty range returns UINT64_MAX |
| `permutation_feistel` | PASS | all blocks once and restartable |
| `reproducibility_feistel` | PASS | same seed gives same first 1000 offsets |
| `restart_feistel` | PASS | next period is a new permutation, same-position overlap=2 |
| `large_sequence_lfsr` | PASS | full range [0,15360000) is a permutation |
| `large_sequence_keyed` | PASS | full range [0,15360000) is a permutation |
| `large_sequence_feistel` | PASS | full range [0,15360000) is a permutation |

All deterministic correctness tests passed.

## 2. Performance benchmarks

Time per operation in nanoseconds, measured with `CLOCK_MONOTONIC`. `init` is averaged over 1,000 range initializations; `step` and `at` use 5 repetitions of 1,000,000 operations, with mean ± sample standard deviation shown. `at` is omitted for LFSR because its public `u_perm_range_at()` wrapper has to walk the legacy state.

| Algorithm | Blocks | init (ns) | step mean ± sd (ns) | at mean ± sd (ns) |
|---|---:|---:|---:|---:|
| lfsr | 1,024 | 42.00 | 4.004 ± 0.024 | — |
| lfsr | 1,048,576 | 42.01 | 3.936 ± 0.015 | — |
| lfsr | 1,048,577 | 45.18 | 3.931 ± 0.009 | — |
| lfsr | 15,360,000 | 50.67 | 9.893 ± 0.021 | — |
| keyed | 1,024 | 19.97 | 2.845 ± 0.012 | 3.199 ± 0.011 |
| keyed | 1,048,576 | 21.55 | 2.861 ± 0.043 | 3.206 ± 0.007 |
| keyed | 1,048,577 | 21.42 | 15.231 ± 0.059 | 15.726 ± 0.072 |
| keyed | 15,360,000 | 22.11 | 4.057 ± 0.036 | 4.314 ± 0.020 |
| feistel | 1,024 | 19.92 | 72.810 ± 0.181 | 74.330 ± 0.151 |
| feistel | 1,048,576 | 22.63 | 72.717 ± 0.345 | 74.027 ± 0.288 |
| feistel | 1,048,577 | 22.79 | 151.858 ± 0.323 | 152.691 ± 0.461 |
| feistel | 15,360,000 | 23.85 | 80.818 ± 1.199 | 81.339 ± 0.147 |

`1,048,577 = 2^20 + 1` is deliberately just above a power of two: cycle walking makes the keyed and Feistel permutations more expensive there than at `2^20` or at the IO500-sized range.

## 3. Repetition, seeding, and small-range collisions

Reproducibility and restart behavior are covered by the deterministic tests above. Seed-flip sensitivity below compares the first 64 outputs after flipping each of the 64 bits of seed 42 at 1,000,000 blocks (4,096 comparisons per algorithm).

| Algorithm | Matching offsets after single seed-bit flips | Max matches in one 64-block pair | Expected random matches |
|---|---:|---:|---:|
| lfsr | 0 / 4096 | 0 | 0.0041 |
| keyed | 0 / 4096 | 0 | 0.0041 |
| feistel | 0 / 4096 | 0 | 0.0041 |

Small-range collision test: 4,096 distinct seeds were used and the full order of each permutation was hashed to count identical permutations.

| Algorithm | Blocks | Unique orders | Seeds with duplicate order | Duplicate-order pairs |
|---|---:|---:|---:|---:|
| lfsr | 256 | 128 | 3968 | 65665 |
| lfsr | 1,000 | 4096 | 0 | 0 |
| lfsr | 1,024 | 511 | 3585 | 16208 |
| keyed | 256 | 3962 | 134 | 136 |
| keyed | 1,000 | 4086 | 10 | 10 |
| keyed | 1,024 | 4086 | 10 | 10 |
| feistel | 256 | 4096 | 0 | 0 |
| feistel | 1,000 | 4096 | 0 | 0 |
| feistel | 1,024 | 4096 | 0 | 0 |

Period-to-period repetition (statistical): for each case, two consecutive periods were generated from the same range and the number of same-position matches was counted over many seeds. Two independent uniform permutations have ~Poisson(1) same-position matches (mean 1; probabilities 0.368, 0.368, 0.184, 0.080 for 0, 1, 2, 3+ matches). Goodness-of-fit uses those four bins (df=3).

| Algorithm | Blocks | Seeds | Mean matches | Max matches | chi-square | p-value | Verdict |
|---|---:|---:|---:|---:|---:|---:|---|
| lfsr | 1,024 | 2048 | 2.9980 | 1024 | 3497.41 | 0.000e+00 | rejected at p<0.001 |
| lfsr | 16,384 | 256 | 1.0000 | 1 | 439.88 | 5.080e-95 | rejected at p<0.001 |
| lfsr | 100,000 | 256 | 1.8711 | 292 | 25.29 | 1.342e-05 | rejected at p<0.001 |
| keyed | 1,024 | 2048 | 1.0732 | 32 | 1787.53 | 0.000e+00 | rejected at p<0.001 |
| keyed | 16,384 | 256 | 0.8984 | 14 | 210.50 | 2.269e-45 | rejected at p<0.001 |
| keyed | 100,000 | 256 | 1.0898 | 14 | 49.08 | 1.256e-10 | rejected at p<0.001 |
| feistel | 1,024 | 2048 | 1.0049 | 6 | 9.07 | 0.02836 | consistent with Poisson(1) |
| feistel | 16,384 | 256 | 1.1484 | 6 | 6.69 | 0.08257 | consistent with Poisson(1) |
| feistel | 100,000 | 256 | 1.0273 | 6 | 5.78 | 0.1229 | consistent with Poisson(1) |

Interpretation:
- The **keyed bit-mixer** has only `k` bits from each key half, so its key space for `2^k` blocks is about `2^(2k)` orders. At small `N` (e.g. 256 blocks, `k=8`) collisions among 4,096 seeds are expected and observed; they become rare at 1,024 blocks and negligible at large IO500-sized ranges (`k=24` gives roughly 48 key bits).
- The **LFSR** has very low seed diversity at exact powers of two: a power-of-two range consists of one maximal-length LFSR whose state is `bits` wide, giving at most `2^(k-1)` nonzero odd starting states. The collision test shows this condition directly; it is not a new regression, but a limitation of the legacy LFSR seeding at power-of-two block counts.
- The **Feistel** permutation showed no collisions in the small-range test. It uses the full key material from the 64-bit seed, at the cost of a higher per-offset operation count.
- **Period-to-period repetition:** Feistel matches the Poisson(1) same-position overlap expectation at all three tested sizes. Keyed and LFSR reject it at all tested sizes: at power-of-two ranges the keyed overlap counts contain no odd values (its low-bit behavior gives an affine parity invariant), while LFSR restarts on a power-of-two range are mostly cyclic shifts with exactly one overlapping position (and 4 of 2,048 seeds repeated the identical period at 1,024 blocks). These are structural, not merely finite-sample, effects.

## 4. Large-sequence spacing and randomness

Full-sequence analysis used 15,360,000 distinct blocks (60 GiB at 4 KiB blocks), seed `0x123456789abcdef0`. Every algorithm returned a complete permutation. Gaps are `|block_t - block_{t-1}|` in blocks. `corr` is the Pearson correlation between consecutive block numbers; the random-permutation expectation is 0 with standard deviation about `1/sqrt(N) = 0.000255`.

| Algorithm | Full range unique | Mean gap (obs / random expected) | Min gap | corr(prev, current) | Positive / negative gaps |
|---|---|---:|---:|---:|---:|
| lfsr | yes | 4882529.45 / 5120000.33 | 1 | 0.047214 | 7681327 / 7678672 |
| keyed | yes | 5120711.93 / 5120000.33 | 2 | -0.000220 | 7680412 / 7679587 |
| feistel | yes | 5120976.08 / 5120000.33 | 1 | -0.000299 | 7680611 / 7679388 |

Spacing tails (observed count vs exact random-permutation expectation, with approximate z-score):

| Algorithm | Gap ≤ 1 | Gap ≤ 8 | Gap ≤ 64 (256 KiB) | Gap ≤ 1024 (4 MiB) |
|---|---:|---:|---:|---:|
| lfsr | 1 / 2.0 (z=-0.71) | 18 / 16.0 (z=+0.50) | 123 / 128.0 (z=-0.44) | 1992 / 2047.9 (z=-1.24) |
| keyed | 0 / 2.0 (z=-1.41) | 13 / 16.0 (z=-0.75) | 142 / 128.0 (z=+1.24) | 2101 / 2047.9 (z=+1.17) |
| feistel | 1 / 2.0 (z=-0.71) | 17 / 16.0 (z=+0.25) | 151 / 128.0 (z=+2.03) | 2062 / 2047.9 (z=+0.31) |

Gap distribution chi-square: 16 equal-probability bins over the full 15,360,000-block sequence, compared with the exact random-permutation gap distribution (df=15):

| Algorithm | chi-square | p-value | Verdict |
|---|---:|---:|---|
| lfsr | 432023.11 | 0.000e+00 | rejected at p<0.001 |
| keyed | 18.80 | 0.2229 | consistent with random gaps |
| feistel | 10.92 | 0.7584 | consistent with random gaps |

Serial pair independence: consecutive blocks mapped to an 8x8 joint grid and compared with the uniform ordered-pair distribution (chi-square, df=63):

| Algorithm | chi-square | p-value | Verdict |
|---|---:|---:|---|
| lfsr | 4378799.77 | 0.000e+00 | rejected at p<0.001 |
| keyed | 42.58 | 0.9774 | consistent with independence |
| feistel | 52.03 | 0.8366 | consistent with independence |

Correlation and rise/fall tests (approximate normal p-values; correlation z = r*sqrt(N-2); rise/fall count tested against the Eulerian mean (N-1)/2 and variance (N+1)/12):

| Algorithm | lag-1 corr | corr z | corr p | rise/fall z | rise/fall p |
|---|---:|---:|---:|---:|---:|
| lfsr | 0.047214 | +185.04 | 0.000e+00 | +1.17 | 0.2407 |
| keyed | -0.000220 | -0.86 | 0.3879 | +0.36 | 0.7154 |
| feistel | -0.000299 | -1.17 | 0.2413 | +0.54 | 0.5889 |

Uniformity of the first 100,000 positions over 64 equal block-range bins (chi-square goodness of fit, df=63; sampling without replacement, so the multinomial p-value is an approximation):

| Algorithm | chi-square | p-value | Verdict |
|---|---:|---:|---|
| lfsr | 103.98 | 0.000889505 | rejected at p<0.001 |
| keyed | 49.75 | 0.887732 | consistent with uniform |
| feistel | 59.06 | 0.61741 | consistent with uniform |

First output block distribution over 4,096 seeds (16 equal block-range bins, chi-square df=15):

| Algorithm | chi-square | p-value | Verdict |
|---|---:|---:|---|
| lfsr | 7.93 | 0.926571 | consistent with uniform |
| keyed | 23.77 | 0.069182 | consistent with uniform |
| feistel | 15.60 | 0.409014 | consistent with uniform |

### Findings
- The **Feistel** permutation passes the deterministic, seed-sensitivity, spacing-tail, gap-distribution, serial-pair, correlation, uniformity, seed-first-distribution, and period-overlap (Poisson) checks. It is the only tested algorithm consistent with random behavior across all these statistical tests and range sizes.
- The **keyed bit-mixer** passes the single-period 15,360,000-block spacing, gap-distribution, serial-pair, correlation, uniformity, and seed-first tests, and is fastest. It fails the statistical period-overlap repetition test at all tested sizes (1,024, 16,384, 100,000 blocks), and on power-of-two ranges the overlap counts contain no odd values at all, reflecting a low-bit affine invariant of the mixer. It also has measurable small-range key-space collisions (see above), so its suitability depends on range size/key requirements.
- The **LFSR** is a valid permutation and reproducible, but is not statistically indistinguishable from a random permutation: its lag-1 correlation is about 0.047214 (vs ~0 for keyed/Feistel), its gap distribution, serial-pair grid, and sampled uniformity tests reject randomness, and its period-overlap test rejects Poisson(1), with structural cyclic-shift behavior and occasional identical consecutive periods on power-of-two ranges. It also has high small-power-of-two seed collisions as noted above. These are expected properties of the legacy LFSR.
- No finite statistical test can prove true randomness; this suite checks the observable properties relevant to IOR's `-z -z -z` access pattern: complete coverage, seed reproducibility, sensitivity to seed changes, absence of repeats within a period, local spacing, gap and serial-pair distributions, lag correlation, rise/fall balance, uniform bin occupancy, seed-first distribution, period-to-period overlap, and collisions across small ranges.

## 5. Reproduce

```sh
python3 test/random/run_suite.py
```

The generated reports are written to `test/random/report.md` and `test/random/test.html`. Use `CC=...` to select a C compiler. No files are committed by the suite.
