/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_VM_H
#define MPLC_VM_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "mplc_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mplc_vm mplc_vm_t;

typedef struct {
    uint8_t       *global_data;
    size_t         global_size;
    uint8_t       *fb_arena;
    size_t         fb_arena_size;
    const uint8_t *code_base;
    size_t         code_size;
    const mplc_io_entry_t *io_map;
    uint32_t       io_count;
    const mplc_fb_instance_t *fb_instances;
    uint32_t       fb_count;
    const mplc_pou_desc_t *pous;
    uint32_t       pou_count;
    uint32_t       max_stack_depth;
} mplc_vm_config_t;

typedef struct {
    uint64_t instructions_executed;
    uint32_t call_depth;
} mplc_vm_stats_t;

/* mplc_vm_run_pou results. Any non-zero result means the POU did not finish. */
typedef enum {
    MPLC_VM_OK              = 0,
    MPLC_VM_ERR_ARG         = -1,
    MPLC_VM_ERR_CALL        = -2, /* unknown POU or call depth exceeded */
    MPLC_VM_ERR_NATIVE_FB   = -3, /* unknown native FB or bad instance */
    MPLC_VM_ERR_OPCODE      = -4,
    MPLC_VM_ERR_CODE_BOUNDS = -5, /* operand, jump or POU outside its code */
    MPLC_VM_ERR_BUDGET      = -6  /* instruction budget exhausted */
} mplc_vm_result_t;

int  mplc_vm_create(mplc_vm_t **out_vm, const mplc_vm_config_t *cfg);
void mplc_vm_destroy(mplc_vm_t *vm);

int  mplc_vm_run_pou(mplc_vm_t *vm, uint16_t pou_id, uint32_t code_offset, uint32_t code_size);
void mplc_vm_reset(mplc_vm_t *vm);
void mplc_vm_get_stats(mplc_vm_t *vm, mplc_vm_stats_t *stats);

/* Instructions allowed from now on, across every mplc_vm_run_pou call and all
 * nested FUNCTION / FUNCTION_BLOCK calls, until set again. 0 = unlimited
 * (default). Counts instructions, never time, so it is deterministic. */
void mplc_vm_set_budget(mplc_vm_t *vm, uint32_t instructions);

/* Offset in the CODE section of the last instruction started, or -1. Only
 * available when built with MPLC_VM_TRACK_LOCATION; off by default because it
 * costs a store per instruction. */
int32_t mplc_vm_last_code_offset(const mplc_vm_t *vm);

/* Operand bytes following an opcode, or -1 if the VM does not implement it. */
int  mplc_vm_operand_size(uint8_t opcode);

#ifdef __cplusplus
}
#endif

#endif /* MPLC_VM_H */
