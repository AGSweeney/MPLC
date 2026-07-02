/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Verifies RETAIN variables persist across a warm restart (runtime
 * destroy + recreate without HAL re-init).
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

static int start_runtime(mplc_runtime_t **rt, const uint8_t *pkg, size_t pkg_size)
{
    mplc_runtime_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_size = 8192U;
    cfg.fb_arena_size = 4096U;
    if (mplc_runtime_create(rt, &cfg) != 0 ||
        mplc_runtime_load_package(*rt, pkg, pkg_size) != 0) {
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    mplc_runtime_t *rt = NULL;
    uint8_t *pkg = NULL;
    size_t pkg_size = 0U;
    int i;
    const char *path = (argc > 1) ? argv[1] : TEST_ST_RETAIN_PKG;

    if (load_file(path, &pkg, &pkg_size) != 0) {
        fprintf(stderr, "failed to read %s\n", path);
        return 1;
    }

    mplc_hal_init(NULL);

    /* Cold start: 3 cycles -> BootCount = 3, RetainedOk stays FALSE. */
    if (start_runtime(&rt, pkg, pkg_size) != 0) {
        fprintf(stderr, "runtime load failed\n");
        return 2;
    }
    for (i = 0; i < 3; i++) {
        if (mplc_runtime_run_cycle(rt) != 0) {
            fprintf(stderr, "cycle failed\n");
            return 3;
        }
    }
    if (mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "RetainedOk high during first run (expected low)\n");
        return 4;
    }
    mplc_runtime_destroy(rt);
    rt = NULL;

    /* Warm restart (no HAL re-init): retained BootCount = 3, so the first
     * cycle increments it to 4 and RetainedOk must go high. */
    if (start_runtime(&rt, pkg, pkg_size) != 0) {
        fprintf(stderr, "runtime reload failed\n");
        return 5;
    }
    if (mplc_runtime_run_cycle(rt) != 0) {
        fprintf(stderr, "cycle failed after warm restart\n");
        return 6;
    }
    if (!mplc_hal_generic_get_digital_out(0U)) {
        fprintf(stderr, "RETAIN FAILED: BootCount not preserved\n");
        return 7;
    }

    printf("st_retain: OK\n");
    mplc_runtime_destroy(rt);
    free(pkg);
    return 0;
}
