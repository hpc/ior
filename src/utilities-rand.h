#ifndef _UTILITIES_RAND_H
#define _UTILITIES_RAND_H

#include <stdint.h>

/* Random permutation algorithms for -z -z -z */
typedef enum {
  IOR_PERM_LFSR = 0,
  IOR_PERM_KEYED,
  IOR_PERM_FEISTEL
} ior_perm_algorithm_t;

typedef struct PermRange PermRange;

/* Legacy LFSR interface, still used internally and by the permutation tests */
typedef struct LFSRRange LFSRRange;

/*
Create a single LFSR for an arbitrary number of blocks covering the full range, e.g. 2^3 + 2^4 + 2^7 file size
*/
LFSRRange * u_lfsr_range_init (uint64_t blocks, uint64_t seed);

/*
Return each block once in random order, then start a new permutation
*/
uint64_t u_lfsr_range_step (LFSRRange * lfsr);

void u_lfsr_range_free (LFSRRange * lfsr);

/*
For testing, the taps of the LFSR with this number of bits
*/
uint64_t u_lfsr_taps (int bits);

/*
Initialize a permutation of the block numbers [0, blocks), selected by seed
and algorithm.
*/
PermRange * u_perm_range_init (uint64_t blocks, uint64_t seed,
                               ior_perm_algorithm_t algorithm);

/*
Return each block once in random order, then start a new permutation
*/
uint64_t u_perm_range_step (PermRange * range);

/*
The i-th block of the current permutation, for any i in [0, blocks)
*/
uint64_t u_perm_range_at (PermRange const * range, uint64_t i);

void u_perm_range_free (PermRange * range);

/*
SipHash-2-4 of the 8-byte little-endian message m, for testing
*/
uint64_t u_siphash24_u64 (uint64_t k0, uint64_t k1, uint64_t m);

#endif
