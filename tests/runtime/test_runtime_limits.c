/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Runaway programs must stop at their instruction budget wherever the loop is,
 * and a rejected reload must leave the running program intact.
 *   test_runtime_limits                  built-in cases
 *   test_runtime_limits runaway PKG      compiled program: input 0 selects the loop
 */

#include "mplc/runtime.h"
#include "mplc/loader.h"
#include "mplc/vm.h"
#include "mplc_endian.h"
#include "mplc_hal.h"
#include "mplc_hal_generic_test.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DATA_SIZE 64U
#define PKG_MAX   2048U
#define SECTIONS  7U

static int g_failures;
static int g_checks;
#define CHECK(cond) do { \
        g_checks++; \
        if (!(cond)) { \
            g_failures++; \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

typedef struct {
    const uint8_t *code;
    uint32_t       size;
    uint8_t        kind;
    uint8_t        flags;
} pou_src_t;

typedef struct {
    uint8_t  bytes[PKG_MAX];
    uint32_t size;
    uint32_t section[SECTIONS]; /* payload offsets, in section-table order */
} pkg_t;

enum { S_CODE, S_DATA, S_SYMTAB, S_IOMAP, S_FBINST, S_TASKS, S_RETAIN };

static uint32_t section_header(uint32_t index, uint32_t field)
{
    return (uint32_t)(sizeof(mplc_pkg_header_t) +
                      index * sizeof(mplc_section_header_t) + field);
}

static void put_section(pkg_t *p, uint32_t index, uint32_t type, uint32_t size)
{
    p->section[index] = p->size;
    mplc_write_le32(p->bytes + section_header(index, 0U), type);
    mplc_write_le32(p->bytes + section_header(index, 4U), p->size);
    mplc_write_le32(p->bytes + section_header(index, 8U), size);
    p->size += size;
}

/* POU ids are 1..count. Every non-init PROGRAM gets its own task.
 * I/O: input 0 at data[0], output 0 at data[1]. One TON at arena offset 0. */
static void build(pkg_t *p, const pou_src_t *pous, uint32_t count)
{
    uint32_t i;
    uint32_t code_size = 0U;
    uint32_t tasks = 0U;
    uint32_t at;

    memset(p, 0, sizeof(*p));
    mplc_write_le32(p->bytes, MPLC_MAGIC);
    mplc_write_le16(p->bytes + 4, MPLC_ABI_VERSION);
    mplc_write_le32(p->bytes + 8, SECTIONS);
    mplc_write_le32(p->bytes + 12, 1000U);
    mplc_write_le32(p->bytes + 16, DATA_SIZE);
    mplc_write_le32(p->bytes + 20, 256U);
    mplc_write_le32(p->bytes + 24, MPLC_MAX_STACK_DEPTH);
    p->size = section_header(SECTIONS, 0U);

    for (i = 0; i < count; i++) {
        code_size += pous[i].size;
        if (pous[i].kind == MPLC_POU_PROGRAM && !(pous[i].flags & MPLC_POU_FLAG_INIT)) {
            tasks++;
        }
    }
    put_section(p, S_CODE, MPLC_SECTION_CODE, code_size);
    put_section(p, S_DATA, MPLC_SECTION_DATA, DATA_SIZE);
    put_section(p, S_SYMTAB, MPLC_SECTION_SYMTAB, count * (uint32_t)sizeof(mplc_pou_desc_t));
    put_section(p, S_IOMAP, MPLC_SECTION_IOMAP, 2U * (uint32_t)sizeof(mplc_io_entry_t));
    put_section(p, S_FBINST, MPLC_SECTION_FBINST, (uint32_t)sizeof(mplc_fb_instance_t));
    put_section(p, S_TASKS, MPLC_SECTION_TASKS, tasks * (uint32_t)sizeof(mplc_task_desc_t));
    put_section(p, S_RETAIN, MPLC_SECTION_RETAIN, 0U);

    at = 0U;
    tasks = 0U;
    for (i = 0; i < count; i++) {
        uint8_t *d = p->bytes + p->section[S_SYMTAB] + i * sizeof(mplc_pou_desc_t);
        memcpy(p->bytes + p->section[S_CODE] + at, pous[i].code, pous[i].size);
        mplc_write_le16(d, (uint16_t)(i + 1U));
        d[2] = pous[i].kind;
        d[3] = pous[i].flags;
        mplc_write_le32(d + 4, at);
        mplc_write_le32(d + 8, pous[i].size);
        at += pous[i].size;
        if (pous[i].kind == MPLC_POU_PROGRAM && !(pous[i].flags & MPLC_POU_FLAG_INIT)) {
            uint8_t *t = p->bytes + p->section[S_TASKS] + tasks++ * sizeof(mplc_task_desc_t);
            mplc_write_le32(t, 1000U);
            mplc_write_le16(t + 8, (uint16_t)(i + 1U));
        }
    }
    p->bytes[p->section[S_IOMAP] + 3U] = MPLC_IO_IN;
    p->bytes[p->section[S_IOMAP] + sizeof(mplc_io_entry_t) + 3U] = MPLC_IO_OUT;
    mplc_write_le32(p->bytes + p->section[S_IOMAP] + sizeof(mplc_io_entry_t) + 4U, 1U);
}

static mplc_runtime_t *new_runtime(uint32_t init_budget, uint32_t scan_budget)
{
    mplc_runtime_t *rt = NULL;
    mplc_runtime_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_size = 8192U;
    cfg.fb_arena_size = 8192U;
    cfg.init_instruction_budget = init_budget;
    cfg.scan_instruction_budget = scan_budget;
    if (mplc_runtime_create(&rt, &cfg) != 0) {
        fprintf(stderr, "runtime allocation failed\n");
        exit(2);
    }
    return rt;
}

/* Exact-size heap copy so ASan sees any read past the image. */
static uint8_t *exact_copy(const uint8_t *bytes, uint32_t size)
{
    uint8_t *copy = (uint8_t *)malloc(size ? size : 1U);
    if (!copy) {
        exit(2);
    }
    memcpy(copy, bytes, size);
    return copy;
}

/* output := TRUE */
static const uint8_t good[] = {
    MPLC_OP_PUSH_BOOL, 1, MPLC_OP_STORE_VAR, MPLC_TYPE_BOOL, 1, 0, 0, 0, MPLC_OP_RET };
static const uint8_t spin[] = { MPLC_OP_JMP, 0, 0, 0, 0 };
static const uint8_t ret_only[] = { MPLC_OP_RET };

#define PROG(c)  { (c), (uint32_t)sizeof(c), MPLC_POU_PROGRAM, 0U }
#define INIT(c)  { (c), (uint32_t)sizeof(c), MPLC_POU_PROGRAM, MPLC_POU_FLAG_INIT }
#define FUNC(c)  { (c), (uint32_t)sizeof(c), MPLC_POU_FUNCTION, 0U }
#define FBLK(c)  { (c), (uint32_t)sizeof(c), MPLC_POU_FUNCTION_BLOCK, 0U }

/* Load + one scan; returns the VM result and the instruction count. */
static int run_once(const pou_src_t *src, uint32_t count, uint32_t init_budget,
                    uint32_t scan_budget, int *load_rc, uint64_t *instructions)
{
    pkg_t p;
    mplc_runtime_t *rt = new_runtime(init_budget, scan_budget);
    int result;
    build(&p, src, count);
    mplc_hal_generic_set_digital_in(0, false);
    mplc_hal_digital_write(0, false);
    *load_rc = mplc_runtime_load_package(rt, p.bytes, p.size);
    if (*load_rc == 0) {
        int rc = mplc_runtime_run_cycle(rt);
        CHECK((rc == 0) == (mplc_runtime_last_vm_result(rt) == 0));
        if (rc != 0) {
            CHECK(!mplc_hal_generic_get_digital_out(0)); /* no partial outputs */
        }
    } else {
        CHECK(mplc_runtime_run_cycle(rt) != 0);
    }
    result = mplc_runtime_last_vm_result(rt);
    if (instructions) {
        *instructions = mplc_runtime_instruction_count(rt);
    }
    mplc_runtime_destroy(rt);
    return result;
}

static void test_budget(void)
{
    /* output := TRUE, then loop / call */
    static const uint8_t out_spin[] = {
        MPLC_OP_PUSH_BOOL, 1, MPLC_OP_STORE_VAR, MPLC_TYPE_BOOL, 1, 0, 0, 0,
        MPLC_OP_JMP, 8, 0, 0, 0 };
    static const uint8_t out_call2[] = {
        MPLC_OP_PUSH_BOOL, 1, MPLC_OP_STORE_VAR, MPLC_TYPE_BOOL, 1, 0, 0, 0,
        MPLC_OP_CALL, 2, 0, MPLC_OP_RET };
    static const uint8_t call_fb3[] = {
        MPLC_OP_PUSH_I32, 8, 0, 0, 0, MPLC_OP_CALL_FB, 3, 0, MPLC_OP_RET };
    static const uint8_t call_self[] = { MPLC_OP_CALL, 1, 0, MPLC_OP_RET };
    /* loop { call 2 }: each call returns, the caller never does */
    static const uint8_t call_loop[] = { MPLC_OP_CALL, 2, 0, MPLC_OP_JMP, 0, 0, 0, 0 };
    static const uint8_t nop4[] = {
        MPLC_OP_NOP, MPLC_OP_NOP, MPLC_OP_NOP, MPLC_OP_RET };

    const pou_src_t in_main[] = { PROG(out_spin) };
    const pou_src_t in_init[] = { PROG(good), INIT(spin) };
    const pou_src_t in_init_call[] = { INIT(out_call2), FUNC(spin), PROG(good) };
    const pou_src_t in_function[] = { PROG(out_call2), FUNC(spin) };
    const pou_src_t in_nested_fb[] = { PROG(out_call2), FUNC(call_fb3), FBLK(spin) };
    const pou_src_t around_calls[] = { PROG(call_loop), FUNC(ret_only) };
    const pou_src_t recursive[] = { PROG(call_self) };
    const pou_src_t two_tasks[] = { PROG(nop4), PROG(nop4) };
    const pou_src_t two_inits[] = { INIT(nop4), INIT(nop4), PROG(good) };
    const pou_src_t init_and_scan[] = { INIT(nop4), PROG(nop4) };
    uint64_t n = 0U;
    int rc = 0;

    CHECK(run_once(in_main, 1U, 0U, 1000U, &rc, &n) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == 0 && n == 1000U); /* exact, not approximate */
    CHECK(run_once(in_function, 2U, 0U, 1000U, &rc, &n) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == 0 && n == 1000U);
    CHECK(run_once(in_nested_fb, 3U, 0U, 1000U, &rc, &n) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == 0 && n == 1000U);
    CHECK(run_once(around_calls, 2U, 0U, 1000U, &rc, &n) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == 0 && n == 1000U);
    CHECK(run_once(recursive, 1U, 0U, 1000U, &rc, &n) == MPLC_VM_ERR_CALL);

    /* initializers: directly, and through a nested call */
    CHECK(run_once(in_init, 2U, 1000U, 0U, &rc, NULL) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == -6);
    CHECK(run_once(in_init_call, 3U, 1000U, 0U, &rc, NULL) == MPLC_VM_ERR_BUDGET);
    CHECK(rc == -6);

    /* one budget per scan / per load, shared by its POUs, and exact */
    CHECK(run_once(two_tasks, 2U, 0U, 8U, &rc, &n) == MPLC_VM_OK && n == 8U);
    CHECK(run_once(two_tasks, 2U, 0U, 7U, &rc, &n) == MPLC_VM_ERR_BUDGET && rc == 0);
    CHECK(run_once(two_inits, 3U, 8U, 0U, &rc, NULL) == MPLC_VM_OK && rc == 0);
    CHECK(run_once(two_inits, 3U, 7U, 0U, &rc, NULL) == MPLC_VM_ERR_BUDGET && rc == -6);
    /* initialization does not consume the scan budget, or the reverse */
    CHECK(run_once(init_and_scan, 2U, 4U, 4U, &rc, &n) == MPLC_VM_OK && n == 8U);

    /* zeroed config: unlimited, as embedded hosts have today; refilled per scan */
    {
        pkg_t p;
        mplc_runtime_t *rt = new_runtime(0U, 0U);
        mplc_runtime_t *tight = new_runtime(0U, 8U);
        uint32_t i;
        build(&p, two_tasks, 2U);
        CHECK(mplc_runtime_load_package(rt, p.bytes, p.size) == 0);
        CHECK(mplc_runtime_load_package(tight, p.bytes, p.size) == 0);
        for (i = 0; i < 500U; i++) {
            CHECK(mplc_runtime_run_cycle(rt) == 0);
            CHECK(mplc_runtime_run_cycle(tight) == 0);
        }
        mplc_runtime_destroy(rt);
        mplc_runtime_destroy(tight);
    }
}

/* MOD54415 loads packages into a live runtime and frees rejected buffers. */
static void test_reload(void)
{
    static const pou_src_t ok[] = { PROG(good) };
    const pou_src_t bad_init[] = { PROG(good), INIT(spin) };
    pkg_t a;
    pkg_t b;
    uint8_t *image;
    mplc_runtime_t *rt = new_runtime(100U, 100U);
    int i;

    build(&a, ok, 1U);
    CHECK(mplc_runtime_run_cycle(rt) != 0); /* nothing loaded */
    CHECK(mplc_runtime_load_package(rt, a.bytes, a.size) == 0);

    image = exact_copy(a.bytes, a.size);
    mplc_write_le32(image, 0U); /* not an MPLC package */
    CHECK(mplc_runtime_load_package(rt, image, a.size) == -2);
    free(image);
    mplc_hal_digital_write(0, false);
    CHECK(mplc_runtime_run_cycle(rt) == 0); /* previous program still runs */
    CHECK(mplc_hal_generic_get_digital_out(0));

    for (i = 0; i < 20; i++) { /* leaks show up under LeakSanitizer */
        CHECK(mplc_runtime_load_package(rt, a.bytes, a.size) == 0);
        CHECK(mplc_runtime_run_cycle(rt) == 0);
    }
    build(&b, bad_init, 2U);
    CHECK(mplc_runtime_load_package(rt, b.bytes, b.size) == -6);
    CHECK(mplc_runtime_run_cycle(rt) != 0); /* half-initialized: not runnable */
    CHECK(mplc_runtime_load_package(rt, a.bytes, a.size) == 0);
    CHECK(mplc_runtime_run_cycle(rt) == 0);
    mplc_runtime_destroy(rt);
}

static uint8_t *read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    size_t n;
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        exit(2);
    }
    buf = (uint8_t *)malloc(1U << 20);
    if (!buf) {
        exit(2);
    }
    n = fread(buf, 1, 1U << 20, f);
    fclose(f);
    *size = (uint32_t)n;
    return buf;
}

static void test_compiled_runaway(const char *path)
{
    uint32_t size = 0U;
    uint8_t *pkg = read_file(path, &size);
    mplc_runtime_t *rt = new_runtime(100000U, 100000U);

    CHECK(mplc_runtime_load_package(rt, pkg, size) == 0);
    mplc_hal_generic_set_digital_in(0, false);
    CHECK(mplc_runtime_run_cycle(rt) == 0);
    CHECK(mplc_hal_generic_get_digital_out(0));
    mplc_hal_digital_write(0, false);
    mplc_hal_generic_set_digital_in(0, true);
    CHECK(mplc_runtime_run_cycle(rt) != 0);
    CHECK(mplc_runtime_last_vm_result(rt) == MPLC_VM_ERR_BUDGET);
    CHECK(!mplc_hal_generic_get_digital_out(0)); /* Done was set, not published */
    mplc_runtime_destroy(rt);
    free(pkg);
}

int main(int argc, char **argv)
{
    mplc_hal_init(NULL);
    if (argc == 3 && strcmp(argv[1], "runaway") == 0) {
        test_compiled_runaway(argv[2]);
    } else {
        test_budget();
        test_reload();
    }
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
