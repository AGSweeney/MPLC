/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * LD conditional jump to a labelled rung: the skipped rung must keep its
 * previous output while the landing rung still executes.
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
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    if (sz <= 0L) {
        fclose(f);
        return -2;
    }
    rewind(f);
    tmp = (uint8_t *)malloc((size_t)sz);
    if (!tmp || fread(tmp, 1U, (size_t)sz, f) != (size_t)sz) {
        free(tmp);
        fclose(f);
        return -3;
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
    const char *path = (argc > 1) ? argv[1] : TEST_LD_JUMP_PKG;

    if (load_file(path, &pkg, &pkg_size) != 0) {
        fprintf(stderr, "failed to read %s\n", path);
        return 1;
    }

    mplc_hal_init(NULL);
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_size = 8192U;
    cfg.fb_arena_size = 4096U;

    if (mplc_runtime_create(&rt, &cfg) != 0 ||
        mplc_runtime_load_package(rt, pkg, pkg_size) != 0) {
        fprintf(stderr, "runtime load failed\n");
        return 2;
    }

    /* No skip: both rungs mirror Dip2 */
    mplc_hal_generic_set_digital_in(0U, false); /* SkipSw */
    mplc_hal_generic_set_digital_in(1U, true);  /* Dip2 */
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (!mplc_hal_generic_get_digital_out(0U) ||
        !mplc_hal_generic_get_digital_out(1U)) {
        fprintf(stderr, "expected Led1 and Led2 high without skip\n");
        return 4;
    }

    /* Skip active with Dip2 low: Led1 keeps its old value, Led2 follows */
    mplc_hal_generic_set_digital_in(0U, true);
    mplc_hal_generic_set_digital_in(1U, false);
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (!mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "jump failed: Led1 rung executed while skipped\n");
        return 5;
    }
    if (mplc_hal_generic_get_digital_out(1U)) {
        fprintf(stderr, "landing rung did not execute\n");
        return 6;
    }

    /* Skip off again: Led1 rung resumes */
    mplc_hal_generic_set_digital_in(0U, false);
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "Led1 rung did not resume after skip\n");
        return 7;
    }

    printf("ld_jump test: OK\n");
    mplc_runtime_destroy(rt);
    free(pkg);
    return 0;
}
