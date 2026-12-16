#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <stdint.h>
#include <assert.h>

#include "utilities-rand.h"

typedef struct {
    int bit_length;       // LFSR length n
    int num_taps;         // Number of taps excluding highest bit
    int taps[4];          // Tap positions (zero-based), max 4 taps here
} LFSRConfig;

// Tap positions are zero-based (LSB = bit 0), excluding the highest bit (bit_length - 1)
// the table of which bit taps for various lengths give maximum length period
// https://datacipy.elektroniche.cz/lfsr_table.pdf
// starts at 2 (2 bits numbered 1-2)
// dummies added to make offsetting into the array easier
// the first digit is how many taps. The rest are the taps or 0 for not a tap
//
// Entries are validated by src/test/rand.c to have the maximal period 2^n - 1.
// Entries 35-63 were found by a search for the lowest maximal-length taps.
//
// An alternative list is here:
// https://ww2.ams.org/journals/mcom/1973-27-124/S0025-5718-1973-0327722-7/S0025-5718-1973-0327722-7.pdf?t=1779476860989
static LFSRConfig lfsr_configs[] =
{
    {0, 1, {0}},               // 0 dummy
    {1, 1, {0}},               // 1 dummy
    {2, 2, {1,0}},             // 2 dummy
    {3, 2, {2,1}},             // 3 validated
    {4 ,2, {3,2}},             // 4 validated
    {5, 2, {4,2}},             // 5 validated
    {6, 4, {5,3,2,0}},         // 6 validated
    {7, 2, {6,2}},             // 7 validated
    {8, 4, {7,3,2,1}},         // 8 validated
    {9, 2, {8,4}},             // 9 validated
    {10, 2, {9,2}},            // 10 validated
    {11, 2, {10,1}},           // 11 validated
    {12, 4, {11,5,3,0}},       // 12 validated
    {13, 4, {12,11,9,8}},      // 13 validated
    {14, 4, {13,12,10,8}},     // 14 validated
    {15, 2, {14,0}},           // 15 validated
    {16, 4, {15,11,2,0}},      // 16 validated
    {17, 2, {16,2}},           // 17 validated
    {18, 2, {17,6}},           // 18 validated
    {19, 4, {18,17,16,12}},    // 19 validated
    {20, 2, {19,2}},           // 20 validated
    {21, 2, {20,1}},           // 21 validated
    {22, 2, {21,0}},           // 22 validated
    {23, 2, {22,4}},           // 23 validated
    {24, 4, {23,6,1,0}},       // 24 validated
    {25, 2, {24,2}},           // 25 validated
    {26, 4, {25,24,23,19}},    // 26 validated
    {27, 4, {26,25,24,21}},    // 27 validated
    {28, 2, {27,2}},           // 28 validated
    {29, 2, {28,1}},           // 29 validated
    {30, 4, {29,28,25,23}},    // 30 validated
    {31, 2, {30,2}},           // 31 validated
    {32, 4, {31,30,29,9}},     // 32 validated
    {33, 2, {32, 12}},         // 33 validated
    {34, 4, {33,32,31,6}},     // 34 validated
    {35, 2, {34,1}},           // 35 validated
    {36, 2, {35,10}},          // 36 validated
    {37, 4, {36,35,34,27}},    // 37 validated
    {38, 4, {37,36,34,24}},    // 38 validated
    {39, 2, {38,3}},           // 39 validated
    {40, 4, {39,38,37,4}},     // 40 validated
    {41, 2, {40,2}},           // 41 validated
    {42, 4, {41,40,39,12}},    // 42 validated
    {43, 4, {42,41,40,30}},    // 43 validated
    {44, 4, {43,42,40,5}},     // 44 validated
    {45, 4, {44,43,41,40}},    // 45 validated
    {46, 4, {45,44,42,36}},    // 46 validated
    {47, 2, {46,4}},           // 47 validated
    {48, 4, {47,46,44,19}},    // 48 validated
    {49, 2, {48,8}},           // 49 validated
    {50, 4, {49,48,47,33}},    // 50 validated
    {51, 4, {50,49,48,22}},    // 51 validated
    {52, 2, {51,2}},           // 52 validated
    {53, 4, {52,51,50,46}},    // 53 validated
    {54, 4, {53,52,51,36}},    // 54 validated
    {55, 2, {54,23}},          // 55 validated
    {56, 4, {55,54,53,13}},    // 56 validated
    {57, 2, {56,6}},           // 57 validated
    {58, 2, {57,18}},          // 58 validated
    {59, 4, {58,57,56,34}},    // 59 validated
    {60, 2, {59,0}},           // 60 validated
    {61, 4, {60,59,58,55}},    // 61 validated
    {62, 4, {61,60,58,33}},    // 62 validated
    {63, 2, {62,0}}            // 63 validated
};

#define NUM_LFSR_CONFIGS (sizeof(lfsr_configs)/sizeof(lfsr_configs[0]))

typedef struct
{
    uint8_t bits;
    uint64_t state;
    uint64_t mask;
} LFSR;

typedef struct
{
    uint8_t lfsr_index;
    LFSR lfsr;
    uint64_t file_base_offset;
    uint64_t remaining; // blocks of this LFSR not yet returned
} LFSR_ELEM;

struct LFSRRange {
  LFSR_ELEM elem[NUM_LFSR_CONFIGS];
  uint8_t rnds_count;
  uint64_t blocks;
  uint64_t remaining; // blocks of all LFSRs not yet returned
  uint64_t rng;       // splitmix64 state to choose the LFSR
};

// splitmix64, a fast 64-bit generator that also mixes nearby seeds well
static uint64_t splitmix64 (uint64_t * x)
{
    uint64_t z = (*x += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint64_t splitmix64_value (uint64_t x)
{
    return splitmix64(&x);
}

void u_lfsr_init (LFSR * lfsr, uint8_t bits, uint64_t seed)
{
    lfsr->bits = bits;
    lfsr->mask = ((1ull << bits) - 1u);
    lfsr->state = seed & lfsr->mask;
}

uint64_t u_lfsr_step (LFSR * lfsr)
{
    uint64_t s = lfsr->state;
    uint8_t feedback = 0;

    switch (lfsr_configs[lfsr->bits].num_taps)
    {
        case 2:
            feedback =
                ((s >> lfsr_configs[lfsr->bits].taps[0]) ^
                 (s >> lfsr_configs[lfsr->bits].taps[1])
                )
                & 1u;
            break;
        case 4:
            feedback =
                ((s >> lfsr_configs[lfsr->bits].taps[0]) ^
                 (s >> lfsr_configs[lfsr->bits].taps[1]) ^
                 (s >> lfsr_configs[lfsr->bits].taps[2]) ^
                 (s >> lfsr_configs[lfsr->bits].taps[3])
                )
                & 1u;
            break;
        default:
            // replace with error
            printf("ERROR: %d\n", lfsr->bits);
            exit(1);
    }

    lfsr->state = ((s << 1) & lfsr->mask) | feedback;

    return lfsr->state;
}

void u_lfsr_print (LFSRConfig * lfsr, uint64_t file_base_offset)
{
    printf ("bit_length: %d num_taps: %d ", lfsr->bit_length, lfsr->num_taps);
    switch (lfsr->num_taps)
    {
        case 2:
            printf ("[0, 1]: %d, %d", lfsr->taps[0], lfsr->taps[1]);
            break;

        case 4:
            printf ("[0, 1, 2, 3]: %d, %d, %d, %d", lfsr->taps[0], lfsr->taps[1], lfsr->taps[2], lfsr->taps[3]);
            break;
    }
    printf (" file_base_offset: %llu\n", (long long unsigned) file_base_offset);
}

LFSRRange * u_lfsr_range_init (uint64_t blocks, uint64_t seed){
  LFSRRange * range = malloc(sizeof(LFSRRange)); // todo safe_malloc()
  memset(range, 0, sizeof (LFSRRange));
  uint64_t b = blocks;
  uint8_t bit_offset = 1;
  uint8_t rnds_count = 0;

  range->blocks = blocks;
  range->remaining = blocks;
  range->rng = seed;
  
  LFSR_ELEM * rnds = range->elem;

  // build the list of LFSR generators based on set bits
  while (b != 0)
  {
      if (b & 1)
      {
          rnds[rnds_count].lfsr_index = bit_offset - 1;
          // any non-zero start state gives the full LFSR sequence
          u_lfsr_init (&rnds[rnds_count].lfsr, bit_offset-1, splitmix64(&range->rng) | 1);
          rnds[rnds_count].remaining = 1ull << (bit_offset - 1);
          if (rnds_count != 0)
          {
              rnds[rnds_count].file_base_offset =
                  (  rnds[rnds_count - 1].file_base_offset
                  + (1ull << rnds[rnds_count - 1].lfsr_index)
                  );
          }
          //print_lfsr (&lfsr_configs[rnds[rnds_count].lfsr_index], rnds[rnds_count].file_base_offset);
          rnds_count++;
      }
      b >>= 1;
      bit_offset++;
  }
  range->rnds_count = rnds_count;

  return range;
}

uint64_t u_lfsr_range_step (LFSRRange * range){
  if (range->rnds_count == 0){
    // must stop
    return -1;
  }
  if (range->remaining == 0){
    // all blocks were returned, start a new permutation
    LFSRRange * next = u_lfsr_range_init(range->blocks, splitmix64(&range->rng));
    *range = *next;
    free(next);
  }

  // randomly choose LFSR weighted by its remaining blocks, so an exhausted one is never chosen
  uint64_t r = splitmix64(&range->rng) % range->remaining;
  int x = 0;
  while (r >= range->elem[x].remaining){
    r -= range->elem[x].remaining;
    x++;
  }
  LFSR_ELEM * rnds = range->elem;
  uint64_t block_to_read = rnds[x].lfsr.state;
  uint64_t base_offset = rnds[x].file_base_offset;
  range->remaining--;
  if(--rnds[x].remaining == 0){
      // the zero state is not in the LFSR sequence, return it last
      return base_offset;
  }

  if (rnds[x].lfsr.bits >= 2){
    u_lfsr_step (&rnds[x].lfsr);
  }
  uint64_t offset = base_offset + block_to_read;
  return offset;
}

void u_lfsr_range_free (LFSRRange * range){
  free(range);
}

// for testing, the taps of the LFSR with this number of bits
uint64_t u_lfsr_taps (int bits){
  uint64_t taps = 0;
  if (bits < 0 || bits >= (int) NUM_LFSR_CONFIGS){
    return 0;
  }
  for (int i = 0; i < lfsr_configs[bits].num_taps; i++){
    taps |= 1ull << lfsr_configs[bits].taps[i];
  }
  return taps;
}


/*
 * Random permutations for -z -z -z.
 *
 * The LFSR implementation above is the original IOR implementation.  It is
 * wrapped here so callers can select between LFSR, the keyed bit-mixer from
 * PR #589, and the keyed Feistel/SipHash permutation from PR #592.
 */
struct PermRange {
  ior_perm_algorithm_t algorithm;
  uint64_t blocks;  /* size of the permutation */
  uint64_t next;    /* position returned by the next u_perm_range_step() */
  union {
    struct {
      LFSRRange *range;
    } lfsr;
    struct {
      uint64_t key;     /* key of the current permutation */
      uint64_t mask;    /* 2^k - 1 */
      int sa, sb;       /* shifts scaled to k bits */
    } keyed;
    struct {
      uint64_t k0, k1;  /* SipHash key of the current permutation */
      int hi, lo;       /* bits in the high and low halves, hi >= lo */
    } feistel;
  } state;
};

/* ---- Keyed bit-mixer permutation (PR #589) ---- */
#define PERM_C2 14029467366897019727ull  /* xxhash64 PRIME64_2 */
#define PERM_C3  1609587929392839161ull  /* xxhash64 PRIME64_3 */

static uint64_t keyed_mix (PermRange const * range, uint64_t x)
{
  uint64_t const m = range->state.keyed.mask;

  x ^= range->state.keyed.key & m;
  x ^= x >> range->state.keyed.sa; x = (x * PERM_C2) & m;
  x ^= x >> range->state.keyed.sb; x = (x * PERM_C3) & m;
  x ^= x >> range->state.keyed.sa;

  x ^= (range->state.keyed.key >> 32) & m;
  x ^= x >> range->state.keyed.sa; x = (x * PERM_C2) & m;
  x ^= x >> range->state.keyed.sb; x = (x * PERM_C3) & m;
  x ^= x >> range->state.keyed.sa;
  return x;
}

static uint64_t keyed_range_at (PermRange const * range, uint64_t i)
{
  uint64_t x;

  x = keyed_mix(range, i);

  /* landed outside [0, blocks), apply the bijection again */
  while (x >= range->blocks){
    x = keyed_mix(range, x);
  }
  return x;
}

/* ---- Keyed Feistel/SipHash permutation (PR #592) ---- */
/* rounds of the Feistel network, even so the halves end where they began */
#define PERM_ROUNDS 8

#define ROTL(x, b) (((x) << (b)) | ((x) >> (64 - (b))))
#define SIPROUND                                                  \
  do {                                                            \
    v0 += v1; v1 = ROTL(v1, 13); v1 ^= v0; v0 = ROTL(v0, 32);     \
    v2 += v3; v3 = ROTL(v3, 16); v3 ^= v2;                        \
    v0 += v3; v3 = ROTL(v3, 21); v3 ^= v0;                        \
    v2 += v1; v1 = ROTL(v1, 17); v1 ^= v2; v2 = ROTL(v2, 32);     \
  } while (0)

/* SipHash-2-4 of the 8-byte little-endian message m */
uint64_t u_siphash24_u64 (uint64_t k0, uint64_t k1, uint64_t m)
{
  uint64_t v0 = k0 ^ 0x736f6d6570736575ull;
  uint64_t v1 = k1 ^ 0x646f72616e646f6dull;
  uint64_t v2 = k0 ^ 0x6c7967656e657261ull;
  uint64_t v3 = k1 ^ 0x7465646279746573ull;
  uint64_t const b = 8ull << 56;  /* message length in the last block */

  v3 ^= m; SIPROUND; SIPROUND; v0 ^= m;
  v3 ^= b; SIPROUND; SIPROUND; v0 ^= b;
  v2 ^= 0xff;
  SIPROUND; SIPROUND; SIPROUND; SIPROUND;
  return v0 ^ v1 ^ v2 ^ v3;
}

static uint64_t low_bits (int n)
{
  return n == 64 ? UINT64_MAX : (1ull << n) - 1;
}

static uint64_t feistel_mix (PermRange const * range, uint64_t x)
{
  int wl = range->state.feistel.hi;
  int wr = range->state.feistel.lo;
  uint64_t l = x >> wr, r = x & low_bits(wr);

  for (int round = 0; round < PERM_ROUNDS; round++){
    /* r has at most 32 bits, so the round number fits above it */
    uint64_t f = u_siphash24_u64(range->state.feistel.k0,
                                 range->state.feistel.k1,
                                 r | (uint64_t) round << 56);
    uint64_t t = (l ^ f) & low_bits(wl);
    int w = wl;

    l = r;
    r = t;
    wl = wr;
    wr = w;
  }
  return l << wr | r;
}

static void feistel_set_key (PermRange * range, uint64_t seed)
{
  range->state.feistel.k0 = splitmix64_value(seed);
  range->state.feistel.k1 = splitmix64_value(range->state.feistel.k0);
}

static uint64_t feistel_range_at (PermRange const * range, uint64_t i)
{
  uint64_t x = feistel_mix(range, i);

  /* landed outside [0, blocks), apply the bijection again */
  while (x >= range->blocks){
    x = feistel_mix(range, x);
  }
  return x;
}

PermRange * u_perm_range_init (uint64_t blocks, uint64_t seed,
                               ior_perm_algorithm_t algorithm)
{
  PermRange * range = calloc(1, sizeof(PermRange));
  if (range == NULL) {
    return NULL;
  }
  range->algorithm = algorithm;
  range->blocks = blocks;

  switch (algorithm) {
    case IOR_PERM_LFSR:
      range->state.lfsr.range = u_lfsr_range_init(blocks, seed);
      if (range->state.lfsr.range == NULL) {
        free(range);
        return NULL;
      }
      break;
    case IOR_PERM_KEYED: {
      int k = 1;
      /* the smallest k with 2^k >= blocks */
      while (k < 64 && (1ull << k) < blocks) {
        k++;
      }
      range->state.keyed.key = splitmix64_value(seed);
      range->state.keyed.mask = k == 64 ? UINT64_MAX : (1ull << k) - 1;
      range->state.keyed.sa = (k + 1) / 2;
      range->state.keyed.sb = (k + 2) / 3;
      break;
    }
    case IOR_PERM_FEISTEL: {
      int k = 2;
      /* the smallest k >= 2 with 2^k >= blocks, so both halves have a bit */
      while (k < 64 && (1ull << k) < blocks) {
        k++;
      }
      range->state.feistel.hi = (k + 1) / 2;
      range->state.feistel.lo = k / 2;
      feistel_set_key(range, seed);
      break;
    }
    default:
      free(range);
      return NULL;
  }
  return range;
}

uint64_t u_perm_range_at (PermRange const * range, uint64_t i)
{
  if (range == NULL || range->blocks == 0) {
    return UINT64_MAX;
  }
  switch (range->algorithm) {
    case IOR_PERM_LFSR: {
      LFSRRange tmp = *range->state.lfsr.range;
      uint64_t value = UINT64_MAX;
      for (uint64_t j = 0; j <= i; j++) {
        value = u_lfsr_range_step(&tmp);
      }
      return value;
    }
    case IOR_PERM_KEYED:
      return keyed_range_at(range, i);
    case IOR_PERM_FEISTEL:
      return feistel_range_at(range, i);
    default:
      return UINT64_MAX;
  }
}

uint64_t u_perm_range_step (PermRange * range)
{
  if (range == NULL || range->blocks == 0) {
    return UINT64_MAX;
  }
  switch (range->algorithm) {
    case IOR_PERM_LFSR:
      return u_lfsr_range_step(range->state.lfsr.range);
    case IOR_PERM_KEYED:
      if (range->next == range->blocks) {
        /* all blocks were returned, start a new permutation */
        range->next = 0;
        range->state.keyed.key = splitmix64_value(range->state.keyed.key);
      }
      return keyed_range_at(range, range->next++);
    case IOR_PERM_FEISTEL:
      if (range->next == range->blocks) {
        /* all blocks were returned, start a new permutation */
        range->next = 0;
        feistel_set_key(range, range->state.feistel.k1);
      }
      return feistel_range_at(range, range->next++);
    default:
      return UINT64_MAX;
  }
}

void u_perm_range_free (PermRange * range)
{
  if (range == NULL) {
    return;
  }
  if (range->algorithm == IOR_PERM_LFSR) {
    u_lfsr_range_free(range->state.lfsr.range);
  }
  free(range);
}
