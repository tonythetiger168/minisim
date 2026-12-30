/* The model of tests/restore/failsnap.sv. */
#include <stdio.h>
#include "msim_snapshot.h"

void model_step(int cnt, int fail) {
    if (cnt == 200) msim_snapshot_now();
    if (cnt == 300 && fail) {
        if (msim_in_replay()) printf("model: replay reached cnt 300\n");
        fflush(stdout);
        msim_fail("model mismatch at cnt 300");
    }
}
