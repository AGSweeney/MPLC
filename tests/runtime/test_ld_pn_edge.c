/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * LD P/N transition-sensing contacts and negated coil behavior.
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
    const char *path = (argc > 1) ? argv[1] : TEST_LD_PN_EDGE_PKG;

    if (load_file(path, &pkg, &pkg_size) != 0) {
        fprintf(stderr, "failed to read %s\n", path);
        return 1;
    }

    mplc_hal_init(NULL);
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_size = 8192U;
    cfg.fb_arena_size = 8192U;

    if (mplc_runtime_create(&rt, &cfg) != 0 ||
        mplc_runtime_load_package(rt, pkg, pkg_size) != 0) {
        fprintf(stderr, "runtime load failed\n");
        return 2;
    }

    /* Dip1 low: no edges; negated coil Led3 must be high */
    mplc_hal_generic_set_digital_in(0U, false);
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (mplc_hal_generic_get_digital_out(0U) ||
        mplc_hal_generic_get_digital_out(1U) ||
        !mplc_hal_generic_get_digital_out(2U)) {
        fprintf(stderr, "initial state wrong (Led1=%d Led2=%d Led3=%d)\n",
                mplc_hal_generic_get_digital_out(0U),
                mplc_hal_generic_get_digital_out(1U),
                mplc_hal_generic_get_digital_out(2U));
        return 4;
    }

    /* Rising edge: P contact passes for exactly one scan */
    mplc_hal_generic_set_digital_in(0U, true);
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (!mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "P contact missed rising edge\n");
        return 5;
    }
    if (mplc_hal_generic_get_digital_out(2U)) {
        fprintf(stderr, "negated coil should be low while Dip1 high\n");
        return 6;
    }
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "P contact must pass for one scan only\n");
        return 7;
    }
    if (mplc_hal_generic_get_digital_out(1U)) {
        fprintf(stderr, "N contact fired without falling edge\n");
        return 8;
    }

    /* Falling edge: N contact sets the latching coil Led2 */
    mplc_hal_generic_set_digital_in(0U, false);
    if (mplc_runtime_run_cycle(rt) != 0) return 3;
    if (!mplc_hal_generic_get_digital_out(1U)) {
        fprintf(stderr, "N contact missed falling edge\n");
        return 9;
    }
    if (!mplc_hal_generic_get_digital_out(2U)) {
        fprintf(stderr, "negated coil should be high again\n");
        return 10;
    }

    printf("ld_pn_edge test: OK\n");
    mplc_runtime_destroy(rt);
    free(pkg);
    return 0;
}
