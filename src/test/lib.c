#include <inttypes.h>
#include <string.h>

#include "../ior.h"
#include "../mdtest.h"
#include "../utilities.h"

static int test_random_packet_offsets(void)
{
  const uint64_t offsets[] = {UINT64_C(1) << 27, UINT64_C(1) << 32};
  uint64_t first[16], later[16];

  update_write_memory_pattern(0, (char *)first, sizeof(first), 123, 0,
                              DATA_RANDOM, IOR_MEMORY_TYPE_CPU);
  for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
    update_write_memory_pattern(offsets[i], (char *)later, sizeof(later), 123, 0,
                                DATA_RANDOM, IOR_MEMORY_TYPE_CPU);
    if (memcmp(first, later, sizeof(first)) == 0) {
      fprintf(stderr, "Random packets repeat at offsets 0 and %" PRIu64 "\n",
              offsets[i]);
      return 1;
    }
    if (verify_memory_pattern(offsets[i], (char *)later, sizeof(later), 123, 0,
                              DATA_RANDOM, IOR_MEMORY_TYPE_CPU) != 0 ||
        verify_memory_pattern(offsets[i], (char *)first, sizeof(first), 123, 0,
                              DATA_RANDOM, IOR_MEMORY_TYPE_CPU) == 0) {
      fprintf(stderr, "Random packet verification failed at offset %" PRIu64 "\n",
              offsets[i]);
      return 1;
    }
  }
  return 0;
}

int main(int argc, char ** argv){
  int rank;
  int ret = 0;

  MPI_Init(& argc, & argv);
  MPI_Comm_rank(MPI_COMM_WORLD, & rank);

  if (rank == 0)
    ret = test_random_packet_offsets();

  if (rank == 0){
    char * param[] = {"./ior", "-a", "DUMMY"};
    IOR_test_t * res = ior_run(3, param, MPI_COMM_SELF, stdout);
    if (res == NULL)
    {
        fprintf(stderr, "Could not run ior\n");
        ret = 1;
    }
    else
    {
        free(res->params.platform);
        free(res);
    }
  }
  if (rank == 0){
    char * param[] = {"./mdtest", "-a", "DUMMY"};
    mdtest_results_t * res = mdtest_run(3, param, MPI_COMM_SELF, stdout);
    if (res == NULL)
    {
        fprintf(stderr, "Could not run mdtest\n");
        ret = 1;
    }
  }
  MPI_Finalize();

  return ret;
}
