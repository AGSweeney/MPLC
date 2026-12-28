/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "mplc/runtime.h"
#include "mplc/loader.h"
#include "mplc/vm.h"
#include "mplc/scheduler.h"
#include "mplc/io.h"
#include "mplc/stdlib.h"
#include "mplc/motion.h"
#include "mplc_hal.h"
#include "mplc_endian.h"
#include <stdlib.h>
#include <string.h>

struct mplc_runtime {
    mplc_loaded_pkg_t   pkg;
    uint8_t            *data_segment;
    size_t              data_segment_size;
    uint8_t            *fb_arena;
    size_t              fb_arena_size;
    mplc_vm_t          *vm;
    mplc_scheduler_t   *scheduler;
    mplc_io_ctx_t       io_ctx;
    uint32_t            init_budget;
    uint32_t            scan_budget;
    int                 last_vm_result;
};

static int runtime_cycle(void *ctx, uint16_t program_id)
{
    mplc_runtime_t *rt = (mplc_runtime_t *)ctx;
    uint32_t i;
    uint32_t dt_us = rt->pkg.header ? MPLC_LE32(rt->pkg.header->default_cycle_us) : 10000U;

    mplc_motion_cycle(dt_us);

    for (i = 0; i < rt->pkg.pou_count; i++) {
        const mplc_pou_desc_t *pou = &rt->pkg.pous[i];
        uint16_t pou_id = MPLC_LE16(pou->pou_id);
        if ((pou->flags & MPLC_POU_FLAG_INIT) != 0U) {
            continue;
        }
        if (pou_id == program_id || (program_id == 0U && pou->kind == MPLC_POU_PROGRAM)) {
            rt->last_vm_result = mplc_vm_run_pou(rt->vm, pou_id,
                                                 MPLC_LE32(pou->code_offset),
                                                 MPLC_LE32(pou->code_size));
            return rt->last_vm_result;
        }
    }
    return 0;
}

#define MPLC_RETAIN_MAGIC 0x4E54524DU /* 'MRTN' */

static uint32_t retain_total_size(const mplc_runtime_t *rt)
{
    uint32_t total = 0U;
    uint32_t i;
    for (i = 0; i < rt->pkg.retain_range_count; i++) {
        total += MPLC_LE32(rt->pkg.retain_ranges[i].size);
    }
    return total;
}

static void runtime_retain_restore(mplc_runtime_t *rt)
{
    uint32_t hdr[2];
    uint32_t pos = sizeof(hdr);
    uint32_t i;

    if (rt->pkg.retain_range_count == 0U || !rt->data_segment) {
        return;
    }
    if (mplc_hal_retain_read(0U, hdr, sizeof(hdr)) != 0) {
        return;
    }
    if (hdr[0] != MPLC_RETAIN_MAGIC || hdr[1] != retain_total_size(rt)) {
        return; /* cold start or layout change: keep initial values */
    }
    for (i = 0; i < rt->pkg.retain_range_count; i++) {
        uint32_t off = MPLC_LE32(rt->pkg.retain_ranges[i].data_offset);
        uint32_t sz = MPLC_LE32(rt->pkg.retain_ranges[i].size);
        if ((size_t)off + sz <= rt->data_segment_size) {
            mplc_hal_retain_read(pos, rt->data_segment + off, sz);
        }
        pos += sz;
    }
}

int mplc_runtime_retain_save(mplc_runtime_t *rt)
{
    uint32_t hdr[2];
    uint32_t pos = sizeof(hdr);
    uint32_t i;

    if (!rt || rt->pkg.retain_range_count == 0U || !rt->data_segment) {
        return 0;
    }
    hdr[0] = MPLC_RETAIN_MAGIC;
    hdr[1] = retain_total_size(rt);
    if (mplc_hal_retain_write(0U, hdr, sizeof(hdr)) != 0) {
        return -1;
    }
    for (i = 0; i < rt->pkg.retain_range_count; i++) {
        uint32_t off = MPLC_LE32(rt->pkg.retain_ranges[i].data_offset);
        uint32_t sz = MPLC_LE32(rt->pkg.retain_ranges[i].size);
        if ((size_t)off + sz <= rt->data_segment_size) {
            if (mplc_hal_retain_write(pos, rt->data_segment + off, sz) != 0) {
                return -1;
            }
        }
        pos += sz;
    }
    return 0;
}

static int runtime_run_init_pous(mplc_runtime_t *rt)
{
    uint32_t i;
    mplc_vm_set_budget(rt->vm, rt->init_budget);
    for (i = 0; i < rt->pkg.pou_count; i++) {
        const mplc_pou_desc_t *pou = &rt->pkg.pous[i];
        if ((pou->flags & MPLC_POU_FLAG_INIT) != 0U) {
            rt->last_vm_result = mplc_vm_run_pou(rt->vm, MPLC_LE16(pou->pou_id),
                                                 MPLC_LE32(pou->code_offset),
                                                 MPLC_LE32(pou->code_size));
            if (rt->last_vm_result != 0) {
                return -1;
            }
        }
    }
    return 0;
}

static void runtime_io_read(void *ctx)
{
    mplc_runtime_t *rt = (mplc_runtime_t *)ctx;
    /* Called once at the start of every cycle: one budget for all its tasks. */
    mplc_vm_set_budget(rt->vm, rt->scan_budget);
    rt->last_vm_result = MPLC_VM_OK;
    mplc_io_read_inputs(&rt->io_ctx);
}

static void runtime_io_write(void *ctx)
{
    mplc_runtime_t *rt = (mplc_runtime_t *)ctx;
    mplc_io_write_outputs(&rt->io_ctx);
}

int mplc_runtime_create(mplc_runtime_t **out_rt, const mplc_runtime_config_t *cfg)
{
    mplc_runtime_t *rt;
    if (!out_rt || !cfg) {
        return -1;
    }
    rt = (mplc_runtime_t *)calloc(1, sizeof(*rt));
    if (!rt) {
        return -2;
    }
    rt->data_segment = (uint8_t *)malloc(cfg->data_size);
    rt->data_segment_size = cfg->data_size;
    rt->fb_arena = (uint8_t *)calloc(1, cfg->fb_arena_size);
    rt->fb_arena_size = cfg->fb_arena_size;
    rt->init_budget = cfg->init_instruction_budget;
    rt->scan_budget = cfg->scan_instruction_budget;
    if (!rt->data_segment || !rt->fb_arena) {
        mplc_runtime_destroy(rt);
        return -3;
    }
    if (cfg->data_segment && cfg->data_size > 0U) {
        memcpy(rt->data_segment, cfg->data_segment, cfg->data_size);
    }
    *out_rt = rt;
    return 0;
}

void mplc_runtime_destroy(mplc_runtime_t *rt)
{
    if (!rt) {
        return;
    }
    mplc_scheduler_destroy(rt->scheduler);
    mplc_vm_destroy(rt->vm);
    free(rt->data_segment);
    free(rt->fb_arena);
    free(rt);
}

/* Drop the loaded program so a failed load can never be executed. */
static void runtime_unload(mplc_runtime_t *rt)
{
    mplc_scheduler_destroy(rt->scheduler);
    mplc_vm_destroy(rt->vm);
    rt->scheduler = NULL;
    rt->vm = NULL;
    memset(&rt->pkg, 0, sizeof(rt->pkg));
    memset(&rt->io_ctx, 0, sizeof(rt->io_ctx));
}

/* Does the package fit the memory this runtime was created with? */
static bool runtime_package_fits(const mplc_runtime_t *rt, const mplc_loaded_pkg_t *pkg)
{
    uint32_t arena = MPLC_LE32(pkg->header->fb_arena_size);
    uint32_t i;

    if (pkg->data_size > rt->data_segment_size || arena > rt->fb_arena_size) {
        return false;
    }
    for (i = 0; i < pkg->fb_count; i++) {
        const mplc_fb_vtable_t *vt = mplc_fb_get_vtable(
            (mplc_native_fb_t)MPLC_LE16(pkg->fb_instances[i].fb_type));
        uint32_t offset = MPLC_LE32(pkg->fb_instances[i].instance_offset);
        if (vt && (vt->instance_size > arena || offset > arena - vt->instance_size)) {
            return false;
        }
    }
    return true;
}

int mplc_runtime_load_package(mplc_runtime_t *rt, const uint8_t *data, size_t size)
{
    mplc_loaded_pkg_t pkg;
    mplc_vm_config_t vm_cfg;
    mplc_scheduler_config_t sched_cfg;
    uint32_t i;

    if (!rt || !data) {
        return -1;
    }
    if (mplc_loader_parse(data, size, &pkg) != 0) {
        return -2;
    }
    if (!runtime_package_fits(rt, &pkg)) {
        return -7;
    }
    runtime_unload(rt);
    rt->pkg = pkg;
    rt->last_vm_result = MPLC_VM_OK;

    if (rt->pkg.data_size > 0U) {
        size_t copy = rt->pkg.data_size;
        if (rt->data_segment) {
            memset(rt->data_segment, 0, copy);
            memcpy(rt->data_segment, rt->pkg.data_base, copy);
        }
    }

    if (rt->fb_arena && rt->fb_arena_size > 0U) {
        memset(rt->fb_arena, 0, rt->fb_arena_size);
    }

    for (i = 0; i < rt->pkg.fb_count; i++) {
        const mplc_fb_vtable_t *vt = mplc_fb_get_vtable(
            (mplc_native_fb_t)MPLC_LE16(rt->pkg.fb_instances[i].fb_type));
        if (vt && vt->init && rt->fb_arena) {
            void *inst = rt->fb_arena + MPLC_LE32(rt->pkg.fb_instances[i].instance_offset);
            vt->init(inst);
        }
    }

    memset(&vm_cfg, 0, sizeof(vm_cfg));
    vm_cfg.global_data = rt->data_segment;
    vm_cfg.global_size = rt->pkg.data_size;
    vm_cfg.fb_arena = rt->fb_arena;
    vm_cfg.fb_arena_size = rt->pkg.header ? MPLC_LE32(rt->pkg.header->fb_arena_size) : 0U;
    vm_cfg.code_base = rt->pkg.code_base;
    vm_cfg.code_size = rt->pkg.code_size;
    vm_cfg.io_map = rt->pkg.io_map;
    vm_cfg.io_count = rt->pkg.io_count;
    vm_cfg.fb_instances = rt->pkg.fb_instances;
    vm_cfg.fb_count = rt->pkg.fb_count;
    vm_cfg.pous = rt->pkg.pous;
    vm_cfg.pou_count = rt->pkg.pou_count;
    vm_cfg.max_stack_depth = rt->pkg.header ? MPLC_LE32(rt->pkg.header->max_stack_depth)
                                            : MPLC_MAX_STACK_DEPTH;

    if (mplc_vm_create(&rt->vm, &vm_cfg) != 0) {
        runtime_unload(rt);
        return -3;
    }

    if (runtime_run_init_pous(rt) != 0) {
        runtime_unload(rt);
        return -6;
    }
    runtime_retain_restore(rt);

    mplc_io_init(&rt->io_ctx, rt->pkg.io_map, rt->pkg.io_count, rt->data_segment, rt->pkg.data_size);

    if (mplc_motion_init(0U) != 0) {
        runtime_unload(rt);
        return -5;
    }

    memset(&sched_cfg, 0, sizeof(sched_cfg));
    sched_cfg.tasks = rt->pkg.tasks;
    sched_cfg.task_count = rt->pkg.task_count;
    sched_cfg.pous = rt->pkg.pous;
    sched_cfg.pou_count = rt->pkg.pou_count;
    sched_cfg.default_cycle_us = rt->pkg.header ? MPLC_LE32(rt->pkg.header->default_cycle_us) : 10000U;

    if (mplc_scheduler_create(&rt->scheduler, &sched_cfg) != 0) {
        runtime_unload(rt);
        return -4;
    }
    mplc_scheduler_set_io_hooks(rt->scheduler, runtime_io_read, runtime_io_write);
    mplc_scheduler_set_cycle_fn(rt->scheduler, runtime_cycle, rt);

    return 0;
}

int mplc_runtime_run_cycle(mplc_runtime_t *rt)
{
    int rc;
    if (!rt || !rt->scheduler) {
        return -1;
    }
    rc = mplc_scheduler_run_once(rt->scheduler);
    if (rc == 0 && rt->pkg.retain_range_count > 0U) {
        mplc_runtime_retain_save(rt);
    }
    return rc;
}

int mplc_runtime_run(mplc_runtime_t *rt, uint32_t max_cycles)
{
    if (!rt || !rt->scheduler) {
        return -1;
    }
    return mplc_scheduler_run(rt->scheduler, runtime_cycle, rt, max_cycles);
}

int mplc_runtime_last_vm_result(const mplc_runtime_t *rt)
{
    return rt ? rt->last_vm_result : MPLC_VM_ERR_ARG;
}

int32_t mplc_runtime_last_code_offset(const mplc_runtime_t *rt)
{
    return rt ? mplc_vm_last_code_offset(rt->vm) : -1;
}

uint64_t mplc_runtime_instruction_count(const mplc_runtime_t *rt)
{
    mplc_vm_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    if (rt) {
        mplc_vm_get_stats(rt->vm, &stats);
    }
    return stats.instructions_executed;
}

bool mplc_runtime_get_bool(mplc_runtime_t *rt, uint32_t offset)
{
    if (!rt || !rt->data_segment || offset >= rt->pkg.data_size) {
        return false;
    }
    return rt->data_segment[offset] != 0U;
}

void mplc_runtime_set_bool(mplc_runtime_t *rt, uint32_t offset, bool value)
{
    if (!rt || !rt->data_segment || offset >= rt->pkg.data_size) {
        return;
    }
    rt->data_segment[offset] = value ? 1U : 0U;
}

int32_t mplc_runtime_get_i32(mplc_runtime_t *rt, uint32_t offset)
{
    int32_t v = 0;
    if (!rt || !rt->data_segment || offset + sizeof(int32_t) > rt->pkg.data_size) {
        return 0;
    }
    memcpy(&v, rt->data_segment + offset, sizeof(v));
    return v;
}

void mplc_runtime_set_i32(mplc_runtime_t *rt, uint32_t offset, int32_t value)
{
    if (!rt || !rt->data_segment || offset + sizeof(int32_t) > rt->pkg.data_size) {
        return;
    }
    memcpy(rt->data_segment + offset, &value, sizeof(value));
}

int64_t mplc_runtime_get_i64(mplc_runtime_t *rt, uint32_t offset)
{
    int64_t v = 0;
    if (!rt || !rt->data_segment || offset + sizeof(int64_t) > rt->pkg.data_size) {
        return 0;
    }
    memcpy(&v, rt->data_segment + offset, sizeof(v));
    return v;
}

void mplc_runtime_set_i64(mplc_runtime_t *rt, uint32_t offset, int64_t value)
{
    if (!rt || !rt->data_segment || offset + sizeof(int64_t) > rt->pkg.data_size) {
        return;
    }
    memcpy(rt->data_segment + offset, &value, sizeof(value));
}

double mplc_runtime_get_lreal(mplc_runtime_t *rt, uint32_t offset)
{
    double v = 0.0;
    if (!rt || !rt->data_segment || offset + sizeof(double) > rt->pkg.data_size) {
        return 0.0;
    }
    memcpy(&v, rt->data_segment + offset, sizeof(v));
    return v;
}

float mplc_runtime_get_real(mplc_runtime_t *rt, uint32_t offset)
{
    float v = 0.0f;
    if (!rt || !rt->data_segment || offset + sizeof(float) > rt->pkg.data_size) {
        return 0.0f;
    }
    memcpy(&v, rt->data_segment + offset, sizeof(v));
    return v;
}

uint32_t mplc_runtime_get_string(mplc_runtime_t *rt, uint32_t offset,
                                 char *buf, uint32_t buf_size)
{
    uint32_t len;
    if (!rt || !rt->data_segment || !buf || buf_size == 0U ||
        offset >= rt->pkg.data_size) {
        if (buf && buf_size > 0U) {
            buf[0] = '\0';
        }
        return 0U;
    }
    len = rt->data_segment[offset];
    if (offset + 1U + len > rt->pkg.data_size) {
        len = (uint32_t)(rt->pkg.data_size - offset - 1U);
    }
    if (len >= buf_size) {
        len = buf_size - 1U;
    }
    memcpy(buf, rt->data_segment + offset + 1U, len);
    buf[len] = '\0';
    return len;
}
