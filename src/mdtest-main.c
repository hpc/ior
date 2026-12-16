#include <stdlib.h>
#include "mdtest.h"
#include "aiori.h"

int main(int argc, char **argv) {
    MPI_Init(&argc, &argv);
    mdtest_results_t *results = mdtest_run(argc, argv, MPI_COMM_WORLD, stdout);
    int status = EXIT_FAILURE;
    if (results != NULL) {
        /* Match ior's exit status without wrapping 256 errors to success. */
        status = results->total_errors > 255 ? 255 : (int)results->total_errors;
        free(results);
    }
    MPI_Finalize();

    return status;
}
