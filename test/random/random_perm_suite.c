#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "utilities-rand.h"

#define LARGE_BLOCKS 15360000ULL
#define UNIFORM_BINS 64
#define UNIFORM_SAMPLE 100000ULL
#define SEED_COUNT 4096ULL
#define SEED_FIRST_BINS 16
#define GAP_BINS 16
#define GRID_BINS 8
#define REPEAT_SEEDS 2048ULL
#define COLLISION_SEEDS 4096ULL
#define BENCH_STEPS 1000000ULL
#define BENCH_REPS 5
#define INIT_REPS 1000

static const ior_perm_algorithm_t algorithms[] = {
  IOR_PERM_LFSR, IOR_PERM_KEYED, IOR_PERM_FEISTEL
};
static const char *algorithm_names[] = { "lfsr", "keyed", "feistel" };

static volatile uint64_t bench_sink;

static uint64_t now_ns(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b)
{
  double x = *(const double *)a;
  double y = *(const double *)b;
  return (x > y) - (x < y);
}

static int cmp_u64(const void *a, const void *b)
{
  uint64_t x = *(const uint64_t *)a;
  uint64_t y = *(const uint64_t *)b;
  return (x > y) - (x < y);
}

static void report_bench(const char *algo, uint64_t blocks, const char *op,
                         double *times, int reps)
{
  double sorted[BENCH_REPS > INIT_REPS ? BENCH_REPS : INIT_REPS];
  double sum = 0.0;
  double mean, var = 0.0;

  if (reps > (int)(sizeof(sorted) / sizeof(sorted[0]))) {
    fprintf(stderr, "too many benchmark reps\n");
    exit(1);
  }
  memcpy(sorted, times, sizeof(double) * (size_t)reps);
  qsort(sorted, (size_t)reps, sizeof(double), cmp_double);
  for (int i = 0; i < reps; i++) {
    sum += times[i];
  }
  mean = sum / reps;
  for (int i = 0; i < reps; i++) {
    double d = times[i] - mean;
    var += d * d;
  }
  var = reps > 1 ? var / (reps - 1) : 0.0;
  printf("BENCH|%s|%llu|%s|%d|%.6f|%.6f|%.6f|%.6f|%.6f\n",
         algo, (unsigned long long)blocks, op, reps, mean,
         sorted[reps / 2], sorted[0], sorted[reps - 1], sqrt(var));
}

static void bench_init(ior_perm_algorithm_t alg, const char *name, uint64_t blocks)
{
  double times[INIT_REPS];

  for (int i = 0; i < INIT_REPS; i++) {
    uint64_t seed = 1234567ULL + (uint64_t)i * 0x9e3779b97f4a7c15ULL;
    uint64_t t0 = now_ns();
    PermRange *range = u_perm_range_init(blocks, seed, alg);
    uint64_t t1 = now_ns();
    if (range == NULL) {
      fprintf(stderr, "init failed\n");
      exit(1);
    }
    times[i] = (double)(t1 - t0);
    u_perm_range_free(range);
  }
  report_bench(name, blocks, "init", times, INIT_REPS);
}

static void bench_step(ior_perm_algorithm_t alg, const char *name, uint64_t blocks)
{
  double times[BENCH_REPS];
  uint64_t ops = BENCH_STEPS;

  for (int r = 0; r < BENCH_REPS; r++) {
    uint64_t seed = 0x123456789abcdef0ULL + (uint64_t)r * 0x9e3779b97f4a7c15ULL;
    PermRange *range = u_perm_range_init(blocks, seed, alg);
    uint64_t sum = 0;
    uint64_t t0;
    uint64_t t1;
    if (range == NULL) {
      fprintf(stderr, "init failed\n");
      exit(1);
    }
    t0 = now_ns();
    for (uint64_t i = 0; i < ops; i++) {
      sum += u_perm_range_step(range);
    }
    t1 = now_ns();
    bench_sink ^= sum;
    times[r] = (double)(t1 - t0) / (double)ops;
    u_perm_range_free(range);
  }
  report_bench(name, blocks, "step", times, BENCH_REPS);
}

static void bench_at(ior_perm_algorithm_t alg, const char *name, uint64_t blocks)
{
  double times[BENCH_REPS];
  uint64_t ops = BENCH_STEPS;

  if (alg == IOR_PERM_LFSR) {
    return;
  }
  for (int r = 0; r < BENCH_REPS; r++) {
    PermRange *range = u_perm_range_init(blocks, 0x123456789abcdef0ULL + (uint64_t)r, alg);
    uint64_t sum = 0;
    uint64_t idx = 0;
    uint64_t t0;
    uint64_t t1;
    if (range == NULL) {
      fprintf(stderr, "init failed\n");
      exit(1);
    }
    t0 = now_ns();
    for (uint64_t i = 0; i < ops; i++) {
      idx += 0x9e3779b97f4a7c15ULL;
      sum += u_perm_range_at(range, idx % blocks);
    }
    t1 = now_ns();
    bench_sink ^= sum;
    times[r] = (double)(t1 - t0) / (double)ops;
    u_perm_range_free(range);
  }
  report_bench(name, blocks, "at", times, BENCH_REPS);
}

static int check_permutation(ior_perm_algorithm_t alg, uint64_t blocks,
                             uint64_t seed, int passes, int check_at)
{
  unsigned char *seen = calloc(blocks ? blocks : 1, 1);
  PermRange *range = u_perm_range_init(blocks, seed, alg);
  int pass;
  int rc = 0;

  if (seen == NULL || range == NULL) {
    fprintf(stderr, "out of memory\n");
    exit(1);
  }
  for (pass = 0; pass < passes && !rc; pass++) {
    memset(seen, 0, blocks);
    for (uint64_t i = 0; i < blocks; i++) {
      uint64_t b = u_perm_range_step(range);
      if (b >= blocks || seen[b] ||
          (check_at && u_perm_range_at(range, i) != b)) {
        rc = 1;
        break;
      }
      seen[b] = 1;
    }
  }
  u_perm_range_free(range);
  free(seen);
  return rc;
}

static void run_correctness_tests(void)
{
  const uint64_t edges[] = {
    0, 1, 2, 3, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65,
    255, 256, 257, 1000, 1023, 1024, 1025, 4096, 4097
  };

  for (size_t a = 0; a < sizeof(algorithms) / sizeof(algorithms[0]); a++) {
    ior_perm_algorithm_t alg = algorithms[a];
    const char *name = algorithm_names[a];
    int rc = 0;
    PermRange *empty = u_perm_range_init(0, 1, alg);
    if (empty == NULL || u_perm_range_step(empty) != UINT64_MAX ||
        u_perm_range_at(empty, 0) != UINT64_MAX) {
      rc = 1;
    }
    u_perm_range_free(empty);
    printf("TEST|empty_range_%s|%s|empty range returns UINT64_MAX\n",
           name, rc ? "FAIL" : "PASS");

    rc = 0;
    for (uint64_t blocks = 0; blocks <= 128; blocks++) {
      for (uint64_t seed = 1; seed <= 8; seed++) {
        rc |= check_permutation(alg, blocks, seed, 2, alg != IOR_PERM_LFSR);
      }
    }
    for (size_t e = 0; e < sizeof(edges) / sizeof(edges[0]); e++) {
      for (uint64_t seed = 1; seed <= 4; seed++) {
        rc |= check_permutation(alg, edges[e], seed, 1,
                                alg != IOR_PERM_LFSR);
      }
    }
    printf("TEST|permutation_%s|%s|all blocks once and restartable\n",
           name, rc ? "FAIL" : "PASS");

    {
      uint64_t blocks = 1000000;
      uint64_t seed = 0x123456789abcdef0ULL;
      PermRange *r1 = u_perm_range_init(blocks, seed, alg);
      PermRange *r2 = u_perm_range_init(blocks, seed, alg);
      rc = 0;
      for (int i = 0; i < 1000; i++) {
        if (u_perm_range_step(r1) != u_perm_range_step(r2)) {
          rc = 1;
          break;
        }
      }
      u_perm_range_free(r1);
      u_perm_range_free(r2);
      printf("TEST|reproducibility_%s|%s|same seed gives same first 1000 offsets\n",
             name, rc ? "FAIL" : "PASS");
    }

    {
      uint64_t blocks = 1024;
      uint64_t seed = 42;
      PermRange *range = u_perm_range_init(blocks, seed, alg);
      uint64_t *first = malloc(sizeof(uint64_t) * blocks);
      uint64_t *second = malloc(sizeof(uint64_t) * blocks);
      unsigned char *seen = calloc(blocks, 1);
      uint64_t overlap = 0;
      rc = 0;
      for (uint64_t i = 0; i < blocks; i++) {
        first[i] = u_perm_range_step(range);
        if (first[i] >= blocks || seen[first[i]]) {
          rc = 1;
        } else {
          seen[first[i]] = 1;
        }
      }
      memset(seen, 0, blocks);
      for (uint64_t i = 0; i < blocks; i++) {
        second[i] = u_perm_range_step(range);
        if (second[i] >= blocks || seen[second[i]]) {
          rc = 1;
        } else {
          seen[second[i]] = 1;
        }
        if (second[i] == first[i]) {
          overlap++;
        }
      }
      if (overlap == blocks) {
        rc = 1;
      }
      printf("TEST|restart_%s|%s|next period is a new permutation, same-position overlap=%llu\n",
             name, rc ? "FAIL" : "PASS", (unsigned long long)overlap);
      free(first);
      free(second);
      free(seen);
      u_perm_range_free(range);
    }
  }
}

static void analyze_large_sequence(ior_perm_algorithm_t alg, const char *name,
                                   uint64_t blocks, uint64_t seed)
{
  PermRange *range = u_perm_range_init(blocks, seed, alg);
  unsigned char *seen = calloc(blocks ? blocks : 1, 1);
  uint64_t hist[UNIFORM_BINS];
  uint64_t gap_hist[GAP_BINS];
  uint64_t gap_edges[GAP_BINS - 1];
  uint64_t grid[GRID_BINS * GRID_BINS];
  uint64_t sample = blocks < UNIFORM_SAMPLE ? blocks : UNIFORM_SAMPLE;
  uint64_t prev = 0;
  uint64_t obs1 = 0, obs8 = 0, obs64 = 0, obs1024 = 0;
  uint64_t positive = 0, negative = 0;
  uint64_t min_gap = UINT64_MAX;
  long double sum_gap = 0.0L;
  long double sx = 0.0L, sy = 0.0L, sxx = 0.0L, syy = 0.0L, sxy = 0.0L;
  int duplicate = 0;

  if (range == NULL || seen == NULL) {
    fprintf(stderr, "out of memory for large sequence\n");
    exit(1);
  }
  memset(hist, 0, sizeof(hist));
  memset(gap_hist, 0, sizeof(gap_hist));
  memset(grid, 0, sizeof(grid));
  for (int k = 1; k < GAP_BINS; k++) {
    long double q = (long double)k / (long double)GAP_BINS;
    long double ratio = 1.0L - sqrtl(1.0L - q);
    uint64_t edge = (uint64_t)(ratio * (long double)blocks);
    if (edge < 1) edge = 1;
    if (edge >= blocks) edge = blocks - 1;
    if (k > 1 && edge <= gap_edges[k - 2]) {
      edge = gap_edges[k - 2] + 1;
    }
    gap_edges[k - 1] = edge;
  }
  for (uint64_t i = 0; i < blocks; i++) {
    uint64_t b = u_perm_range_step(range);
    if (b >= blocks || seen[b]) {
      duplicate = 1;
    } else {
      seen[b] = 1;
    }
    if (i < sample) {
      uint64_t bin = (b * UNIFORM_BINS) / blocks;
      if (bin >= UNIFORM_BINS) {
        bin = UNIFORM_BINS - 1;
      }
      hist[bin]++;
    }
    if (i > 0) {
      uint64_t gap = b > prev ? b - prev : prev - b;
      if (gap <= 1) obs1++;
      if (gap <= 8) obs8++;
      if (gap <= 64) obs64++;
      if (gap <= 1024) obs1024++;
      if (b > prev) positive++; else negative++;
      {
        int gb = 0;
        while (gb < GAP_BINS - 1 && gap > gap_edges[gb]) {
          gb++;
        }
        gap_hist[gb]++;
      }
      {
        uint64_t c1 = (prev * GRID_BINS) / blocks;
        uint64_t c2 = (b * GRID_BINS) / blocks;
        grid[c1 * GRID_BINS + c2]++;
      }
      if (gap < min_gap) min_gap = gap;
      sum_gap += (long double)gap;
      sx += (long double)prev;
      sy += (long double)b;
      sxx += (long double)prev * (long double)prev;
      syy += (long double)b * (long double)b;
      sxy += (long double)prev * (long double)b;
    }
    prev = b;
  }
  {
    uint64_t pairs = blocks > 0 ? blocks - 1 : 0;
    long double cov = (long double)pairs * sxy - sx * sy;
    long double vx = (long double)pairs * sxx - sx * sx;
    long double vy = (long double)pairs * syy - sy * sy;
    long double corr = (vx > 0.0L && vy > 0.0L) ? cov / sqrtl(vx * vy) : 0.0L;
    long double mean_gap = pairs > 0 ? sum_gap / (long double)pairs : 0.0L;

    printf("SPACING|%s|%llu|%llu|%.9Lg|%.9Lg|%llu|%llu|%llu|%llu|%llu|%llu|%llu\n",
           name, (unsigned long long)blocks, (unsigned long long)pairs,
           corr, mean_gap, (unsigned long long)min_gap,
           (unsigned long long)obs1, (unsigned long long)obs8,
           (unsigned long long)obs64, (unsigned long long)obs1024,
           (unsigned long long)positive, (unsigned long long)negative);
  }
  printf("UNIFORM|%s|%llu|%llu|%d", name,
         (unsigned long long)blocks, (unsigned long long)sample, UNIFORM_BINS);
  for (int i = 0; i < UNIFORM_BINS; i++) {
    printf("|%llu", (unsigned long long)hist[i]);
  }
  printf("\n");
  printf("GAP|%s|%llu|%d|", name, (unsigned long long)blocks, GAP_BINS);
  for (int i = 0; i < GAP_BINS - 1; i++) {
    printf("%s%llu", i ? "," : "", (unsigned long long)gap_edges[i]);
  }
  printf("|");
  for (int i = 0; i < GAP_BINS; i++) {
    printf("%s%llu", i ? "," : "", (unsigned long long)gap_hist[i]);
  }
  printf("\n");
  printf("GRID|%s|%llu|%d|", name, (unsigned long long)blocks, GRID_BINS);
  for (int i = 0; i < GRID_BINS * GRID_BINS; i++) {
    printf("%s%llu", i ? "," : "", (unsigned long long)grid[i]);
  }
  printf("\n");
  printf("TEST|large_sequence_%s|%s|full range [0,%llu) is a permutation\n",
         name, duplicate ? "FAIL" : "PASS", (unsigned long long)blocks);
  u_perm_range_free(range);
  free(seen);
}

static uint64_t range_hash(uint64_t blocks, uint64_t seed,
                           ior_perm_algorithm_t alg)
{
  PermRange *range = u_perm_range_init(blocks, seed, alg);
  uint64_t hash = 1469598103934665603ULL;
  if (range == NULL) {
    fprintf(stderr, "init failed\n");
    exit(1);
  }
  for (uint64_t i = 0; i < blocks; i++) {
    uint64_t b = u_perm_range_step(range);
    hash ^= b + 0x9e3779b97f4a7c15ULL;
    hash *= 1099511628211ULL;
  }
  u_perm_range_free(range);
  return hash;
}

static void analyze_seeds(void)
{
  for (size_t a = 0; a < sizeof(algorithms) / sizeof(algorithms[0]); a++) {
    ior_perm_algorithm_t alg = algorithms[a];
    const char *name = algorithm_names[a];
    uint64_t counts[SEED_FIRST_BINS];
    uint64_t hashes[SEED_COUNT];
    uint64_t same_total = 0;
    uint64_t max_same = 0;
    uint64_t base[64];

    memset(counts, 0, sizeof(counts));
    for (uint64_t i = 0; i < SEED_COUNT; i++) {
      uint64_t seed = (uint64_t)i * 0x9e3779b97f4a7c15ULL + 1;
      PermRange *range = u_perm_range_init(LARGE_BLOCKS, seed, alg);
      uint64_t b = u_perm_range_step(range);
      u_perm_range_free(range);
      counts[(b * SEED_FIRST_BINS) / LARGE_BLOCKS]++;
    }
    printf("SEEDFIRST|%s|%llu|%llu|%d",
           name, (unsigned long long)LARGE_BLOCKS,
           (unsigned long long)SEED_COUNT, SEED_FIRST_BINS);
    for (int i = 0; i < SEED_FIRST_BINS; i++) {
      printf("|%llu", (unsigned long long)counts[i]);
    }
    printf("\n");

    {
      uint64_t blocks = 1000000;
      uint64_t seed = 42;
      PermRange *base_range = u_perm_range_init(blocks, seed, alg);
      for (int i = 0; i < 64; i++) {
        base[i] = u_perm_range_step(base_range);
      }
      u_perm_range_free(base_range);
      for (int bit = 0; bit < 64; bit++) {
        uint64_t flipped = seed ^ (1ULL << bit);
        PermRange *range = u_perm_range_init(blocks, flipped, alg);
        uint64_t same = 0;
        for (int i = 0; i < 64; i++) {
          if (u_perm_range_step(range) == base[i]) {
            same++;
          }
        }
        u_perm_range_free(range);
        same_total += same;
        if (same > max_same) {
          max_same = same;
        }
      }
      printf("SEEDFLIP|%s|%llu|64|%llu|%llu|%llu\n",
             name, (unsigned long long)blocks,
             (unsigned long long)same_total, (unsigned long long)max_same,
             (unsigned long long)(64 * 64));
    }

    {
      const uint64_t sizes[] = { 256, 1000, 1024 };
      for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        uint64_t blocks = sizes[s];
        for (uint64_t i = 0; i < COLLISION_SEEDS; i++) {
          uint64_t seed = (uint64_t)i * 0x9e3779b97f4a7c15ULL + 7;
          hashes[i] = range_hash(blocks, seed, alg);
        }
        qsort(hashes, COLLISION_SEEDS, sizeof(uint64_t), cmp_u64);
        uint64_t unique = 0;
        uint64_t collisions = 0;
        for (uint64_t i = 0; i < COLLISION_SEEDS;) {
          uint64_t j = i + 1;
          while (j < COLLISION_SEEDS && hashes[j] == hashes[i]) {
            j++;
          }
          {
            uint64_t n = j - i;
            collisions += n * (n - 1) / 2;
          }
          unique++;
          i = j;
        }
        printf("COLLISION|%s|%llu|%llu|%llu|%llu|%llu\n",
               name, (unsigned long long)blocks,
               (unsigned long long)COLLISION_SEEDS,
               (unsigned long long)unique,
               (unsigned long long)(COLLISION_SEEDS - unique),
               (unsigned long long)collisions);
      }
    }
  }
}

static void analyze_repetition(void)
{
  const struct {
    uint64_t blocks;
    uint64_t seeds;
  } cases[] = {
    { 1024, 2048 },
    { 16384, 256 },
    { 100000, 256 }
  };

  for (size_t a = 0; a < sizeof(algorithms) / sizeof(algorithms[0]); a++) {
    ior_perm_algorithm_t alg = algorithms[a];
    const char *name = algorithm_names[a];
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
      uint64_t blocks = cases[c].blocks;
      uint64_t seeds = cases[c].seeds;
      uint64_t counts[4];
      uint64_t total_matches = 0;
      uint64_t max_matches = 0;
      uint64_t *first = malloc(sizeof(uint64_t) * blocks);
      uint64_t *second = malloc(sizeof(uint64_t) * blocks);

      if (first == NULL || second == NULL) {
        fprintf(stderr, "out of memory for repetition test\n");
        exit(1);
      }
      memset(counts, 0, sizeof(counts));
      for (uint64_t i = 0; i < seeds; i++) {
        uint64_t seed = (uint64_t)i * 0x9e3779b97f4a7c15ULL + 0x123456789abcdef0ULL;
        PermRange *range = u_perm_range_init(blocks, seed, alg);
        uint64_t matches = 0;
        if (range == NULL) {
          fprintf(stderr, "init failed\n");
          exit(1);
        }
        for (uint64_t j = 0; j < blocks; j++) {
          first[j] = u_perm_range_step(range);
        }
        for (uint64_t j = 0; j < blocks; j++) {
          second[j] = u_perm_range_step(range);
          if (second[j] == first[j]) {
            matches++;
          }
        }
        u_perm_range_free(range);
        total_matches += matches;
        if (matches > max_matches) {
          max_matches = matches;
        }
        counts[matches < 3 ? matches : 3]++;
      }
      printf("REPEAT|%s|%llu|%llu|%.6f|%llu",
             name, (unsigned long long)blocks, (unsigned long long)seeds,
             (double)total_matches / (double)seeds,
             (unsigned long long)max_matches);
      for (int i = 0; i < 4; i++) {
        printf("|%llu", (unsigned long long)counts[i]);
      }
      printf("\n");
      free(first);
      free(second);
    }
  }
}

static void run_benchmarks(void)
{
  const uint64_t sizes[] = { 1024, 1048576, 1048577, LARGE_BLOCKS };

  for (size_t a = 0; a < sizeof(algorithms) / sizeof(algorithms[0]); a++) {
    ior_perm_algorithm_t alg = algorithms[a];
    const char *name = algorithm_names[a];
    for (size_t s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
      bench_init(alg, name, sizes[s]);
      bench_step(alg, name, sizes[s]);
      bench_at(alg, name, sizes[s]);
    }
  }
}

int main(int argc, char **argv)
{
  const char *mode = argc > 1 ? argv[1] : "all";

  if (strcmp(mode, "tests") == 0) {
    run_correctness_tests();
    return 0;
  }
  if (strcmp(mode, "analyze") == 0) {
    for (size_t a = 0; a < sizeof(algorithms) / sizeof(algorithms[0]); a++) {
      analyze_large_sequence(algorithms[a], algorithm_names[a],
                             LARGE_BLOCKS, 0x123456789abcdef0ULL);
    }
    analyze_seeds();
    analyze_repetition();
    return 0;
  }
  if (strcmp(mode, "bench") == 0) {
    run_benchmarks();
    return 0;
  }
  if (strcmp(mode, "all") == 0) {
    run_correctness_tests();
    analyze_large_sequence(algorithms[0], algorithm_names[0],
                           LARGE_BLOCKS, 0x123456789abcdef0ULL);
    analyze_large_sequence(algorithms[1], algorithm_names[1],
                           LARGE_BLOCKS, 0x123456789abcdef0ULL);
    analyze_large_sequence(algorithms[2], algorithm_names[2],
                           LARGE_BLOCKS, 0x123456789abcdef0ULL);
    analyze_seeds();
    analyze_repetition();
    run_benchmarks();
    return 0;
  }
  fprintf(stderr, "usage: %s [all|tests|analyze|bench]\n", argv[0]);
  return 1;
}
