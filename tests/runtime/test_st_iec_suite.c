/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * End-to-end check of the IEC 61131-3 ST feature suite: compiles from
 * tests/compiler/st_iec_suite.st, runs it, and verifies the Pass1..Pass8
 * outputs plus the timed Debounce FB output.
 */

#include "mplc/runtime.h"
#include "mplc_hal.h"
#include "../platforms/generic/mplc_hal_generic_test.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int load_file(const char *path, uint8_t **buf, size_t *size)
{
    FILE *f = fopen(path, "rb");
    long sz;
    uint8_t *tmp;

    if (!f) {
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -2;
    }
    sz = ftell(f);
    if (sz <= 0L) {
        fclose(f);
        return -3;
    }
    rewind(f);
    tmp = (uint8_t *)malloc((size_t)sz);
    if (!tmp) {
        fclose(f);
        return -4;
    }
    if (fread(tmp, 1U, (size_t)sz, f) != (size_t)sz) {
        free(tmp);
        fclose(f);
        return -5;
    }
    fclose(f);
    *buf = tmp;
    *size = (size_t)sz;
    return 0;
}

int main(int argc, char **argv)
{
    mplc_runtime_t *rt = NULL;
    mplc_runtime_config_t cfg;
    uint8_t *pkg = NULL;
    size_t pkg_size = 0U;
    int i;
    int failures = 0;
    const char *path = (argc > 1) ? argv[1] : TEST_ST_IEC_SUITE_PKG;

    if (load_file(path, &pkg, &pkg_size) != 0) {
        fprintf(stderr, "failed to read %s\n", path);
        return 1;
    }

    mplc_hal_init(NULL);
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_size = 16384U;
    cfg.fb_arena_size = 8192U;

    if (mplc_runtime_create(&rt, &cfg) != 0 ||
        mplc_runtime_load_package(rt, pkg, pkg_size) != 0) {
        fprintf(stderr, "runtime load failed\n");
        free(pkg);
        return 2;
    }

    if (mplc_runtime_run_cycle(rt) != 0) {
        fprintf(stderr, "cycle failed\n");
        return 3;
    }

    for (i = 0; i < 8; i++) {
        if (!mplc_hal_generic_get_digital_out((uint16_t)i)) {
            fprintf(stderr, "Pass%d group FAILED\n", i + 1);
            failures++;
        }
    }

    /* Debounce FB (nested TON, PT=50ms): must be low right after start,
     * high after >50ms of accumulated time. */
    if (mplc_hal_generic_get_digital_out(9U)) {
        fprintf(stderr, "DebOut unexpectedly high before 50ms\n");
        failures++;
    }
    /* Each scheduler cycle advances the generic HAL clock by the cycle
     * time (10ms). Run enough cycles to pass the 50ms debounce. */
    for (i = 0; i < 8; i++) {
        if (mplc_runtime_run_cycle(rt) != 0) {
            fprintf(stderr, "cycle failed\n");
            return 3;
        }
    }
    if (!mplc_hal_generic_get_digital_out(9U)) {
        fprintf(stderr, "DebOut FAILED: expected high after 80ms\n");
        failures++;
    }

    if (failures > 0) {
        return 4;
    }

    printf("st_iec_suite: all groups OK\n");
    mplc_runtime_destroy(rt);
    free(pkg);
    return 0;
}
