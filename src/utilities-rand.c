/*
 * Keyed random permutation of the block numbers [0, blocks), used by -z -z -z.
 *
 * Let k be the smallest number with 2^k >= blocks (at least 2).  feistel() is
 * a bijection on the k-bit numbers [0, 2^k) selected by a 128-bit key: an
 * unbalanced Feistel network on halves of ceil(k/2) and floor(k/2) bits,
 * with SipHash-2-4 as the round function.  A Feistel network is a bijection
 * whatever its round function, so no constants need tuning for any k, and
 * with a pseudorandom round function the order cannot be predicted from the
 * blocks already read without the key.
 *
 * The i-th block is feistel(i), re-applied while the result is >= blocks
 * (cycle walking).  This keeps a bijection on [0, blocks), and as
 * 2^k < 2 * blocks it takes fewer than 2 applications on average.
 *
 * Luby & Rackoff, "How to Construct Pseudorandom Permutations from
 * Pseudorandom Functions" (1988); Black & Rogaway, "Ciphers with Arbitrary
 * Finite Domains" (2002); Aumasson & Bernstein, "SipHash: a fast short-input
 * PRF" (2012).
 */
#include <stdlib.h>
#include <stdint.h>

#include "utilities-rand.h"

/* rounds of the Feistel network, even so the halves end where they began */
#define PERM_ROUNDS 8

struct PermRange {
  uint64_t blocks;  /* size of the permutation */
  uint64_t k0, k1;  /* SipHash key of the current permutation */
  uint64_t next;    /* position returned by the next u_perm_range_step() */
  int hi, lo;       /* bits in the high and low halves, hi >= lo */
};

// splitmix64, a fast 64-bit generator that also mixes nearby seeds well
static uint64_t splitmix64 (uint64_t x)
{
  uint64_t z = x + 0x9e3779b97f4a7c15ull;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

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

static uint64_t feistel (PermRange const * range, uint64_t x)
{
  int wl = range->hi, wr = range->lo;
  uint64_t l = x >> wr, r = x & low_bits(wr);

  for (int round = 0; round < PERM_ROUNDS; round++){
    /* r has at most 32 bits, so the round number fits above it */
    uint64_t f = u_siphash24_u64(range->k0, range->k1, r | (uint64_t) round << 56);
    uint64_t t = (l ^ f) & low_bits(wl);
    int w = wl;

    l = r;
    r = t;
    wl = wr;
    wr = w;
  }
  return l << wr | r;
}

static void set_key (PermRange * range, uint64_t seed)
{
  range->k0 = splitmix64(seed);
  range->k1 = splitmix64(range->k0);
}

PermRange * u_perm_range_init (uint64_t blocks, uint64_t seed){
  PermRange * range = calloc(1, sizeof(PermRange));
  int k = 2;

  if (range == NULL){
    return NULL;
  }
  // the smallest k >= 2 with 2^k >= blocks, so both halves have a bit
  while (k < 64 && (1ull << k) < blocks){
    k++;
  }
  range->blocks = blocks;
  range->hi = (k + 1) / 2;
  range->lo = k / 2;
  set_key(range, seed);
  return range;
}

uint64_t u_perm_range_at (PermRange const * range, uint64_t i){
  uint64_t x;

  if (range->blocks == 0){
    // no block to return
    return -1;
  }
  x = feistel(range, i);

  // landed outside [0, blocks), apply the bijection again
  while (x >= range->blocks){
    x = feistel(range, x);
  }
  return x;
}

uint64_t u_perm_range_step (PermRange * range){
  if (range->blocks == 0){
    // must stop
    return -1;
  }
  if (range->next == range->blocks){
    // all blocks were returned, start a new permutation
    range->next = 0;
    set_key(range, range->k1);
  }
  return u_perm_range_at(range, range->next++);
}

void u_perm_range_free (PermRange * range){
  free(range);
}
