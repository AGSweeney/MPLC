/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_RUNTIME_H
#define MPLC_RUNTIME_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "mplc_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mplc_runtime mplc_runtime_t;

typedef struct {
    const uint8_t *image;
    size_t         image_size;
    void          *data_segment;
    size_t         data_size;
    void          *fb_arena;
    size_t         fb_arena_size;
    /* Optional VM instruction budgets; 0 = unlimited (zeroed configs keep the
     * original behaviour). init covers all initializer POUs of one load; scan
     * covers all tasks of one cycle. Both include nested calls. */
    uint32_t       init_instruction_budget;
    uint32_t       scan_instruction_budget;
} mplc_runtime_config_t;

int  mplc_runtime_create(mplc_runtime_t **out_rt, const mplc_runtime_config_t *cfg);
void mplc_runtime_destroy(mplc_runtime_t *rt);

/* Load, or replace, the running package. `data` is not copied and must outlive
 * the runtime or the next successful load. Returns 0, or:
 *   -1 argument, -2 invalid package, -7 data or FB arena larger than this
 *      runtime provides: rejected up front, a previously loaded program is
 *      untouched and still runnable;
 *   -3 VM, -4 scheduler, -5 motion, -6 initializer fault: no program is loaded. */
int  mplc_runtime_load_package(mplc_runtime_t *rt, const uint8_t *data, size_t size);
int  mplc_runtime_run_cycle(mplc_runtime_t *rt);
int  mplc_runtime_run(mplc_runtime_t *rt, uint32_t max_cycles);

/* mplc_vm_result_t of the most recent initializer or cycle execution. A faulted
 * cycle never writes outputs to the HAL. */
int  mplc_runtime_last_vm_result(const mplc_runtime_t *rt);
/* See mplc_vm_last_code_offset: where a faulted cycle or initializer stopped. */
int32_t mplc_runtime_last_code_offset(const mplc_runtime_t *rt);
/* VM instructions executed since the package was loaded, initializers included. */
uint64_t mplc_runtime_instruction_count(const mplc_runtime_t *rt);

bool mplc_runtime_get_bool(mplc_runtime_t *rt, uint32_t offset);
void mplc_runtime_set_bool(mplc_runtime_t *rt, uint32_t offset, bool value);
int32_t mplc_runtime_get_i32(mplc_runtime_t *rt, uint32_t offset);
void mplc_runtime_set_i32(mplc_runtime_t *rt, uint32_t offset, int32_t value);
int64_t mplc_runtime_get_i64(mplc_runtime_t *rt, uint32_t offset);
void mplc_runtime_set_i64(mplc_runtime_t *rt, uint32_t offset, int64_t value);
double mplc_runtime_get_lreal(mplc_runtime_t *rt, uint32_t offset);
float  mplc_runtime_get_real(mplc_runtime_t *rt, uint32_t offset);
/* Copy STRING var ([len][bytes]) at offset into buf as NUL-terminated C string. */
uint32_t mplc_runtime_get_string(mplc_runtime_t *rt, uint32_t offset,
                                 char *buf, uint32_t buf_size);

/* Persist RETAIN-marked data ranges via the HAL retain area. */
int mplc_runtime_retain_save(mplc_runtime_t *rt);

#ifdef __cplusplus
}
#endif

#endif /* MPLC_RUNTIME_H */
