#include <mpi.h>
#include <stdlib.h>

#include "md-workbench.h"

int main(int argc, char ** argv){
  MPI_Init(& argc, & argv);
  //phase_stat_t* results =
  mdworkbench_results_t *results = md_workbench_run(argc, argv, MPI_COMM_WORLD, stdout);
  // API check, access the results of the first phase which is precrate.
  //printf("Max op runtime: %f\n", results->max_op_time);
  free(results);
  MPI_Finalize();
  return 0;
}
