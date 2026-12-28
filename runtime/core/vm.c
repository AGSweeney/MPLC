/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "mplc/vm.h"
#include "mplc/stdlib.h"
#include "mplc_endian.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef union {
    bool     b;
    int32_t  i32;
    int64_t  i64;
    double   r64;
} mplc_stack_val_t;

typedef struct {
    const uint8_t *ret_pc;
    const uint8_t *ret_end;
    uint32_t       ret_code_offset;
    uint32_t       ret_inst_base;
    uint16_t       ret_pou;
} mplc_frame_t;

struct mplc_vm {
    mplc_vm_config_t  cfg;
    mplc_stack_val_t  stack[MPLC_MAX_STACK_DEPTH];
    int32_t           sp;
    mplc_frame_t      frames[MPLC_MAX_CALL_DEPTH];
    int32_t           fp;
    uint32_t          inst_base;
    mplc_vm_stats_t   stats;
    uint16_t          current_pou;
    bool              budget_limited;
    uint32_t          budget;
#ifdef MPLC_VM_TRACK_LOCATION
    const uint8_t    *at;      /* instruction being executed */
#endif
};

/* Operand byte count + 1 for every implemented opcode; 0 = not implemented. */
static const uint8_t g_operand_size[256] = {
    [MPLC_OP_NOP] = 1, [MPLC_OP_DUP] = 1, [MPLC_OP_DROP] = 1, [MPLC_OP_PUSH_BASE] = 1,
    [MPLC_OP_AND] = 1, [MPLC_OP_OR] = 1, [MPLC_OP_XOR] = 1, [MPLC_OP_NOT] = 1,
    [MPLC_OP_ADD_I32] = 1, [MPLC_OP_SUB_I32] = 1, [MPLC_OP_MUL_I32] = 1, [MPLC_OP_DIV_I32] = 1,
    [MPLC_OP_MOD_I32] = 1, [MPLC_OP_DIV_U32] = 1, [MPLC_OP_MOD_U32] = 1, [MPLC_OP_NEG_I32] = 1,
    [MPLC_OP_ADD_R64] = 1, [MPLC_OP_SUB_R64] = 1, [MPLC_OP_MUL_R64] = 1, [MPLC_OP_DIV_R64] = 1,
    [MPLC_OP_NEG_R64] = 1, [MPLC_OP_ADD_I64] = 1, [MPLC_OP_SUB_I64] = 1, [MPLC_OP_MUL_I64] = 1,
    [MPLC_OP_DIV_I64] = 1, [MPLC_OP_MOD_I64] = 1, [MPLC_OP_DIV_U64] = 1, [MPLC_OP_MOD_U64] = 1,
    [MPLC_OP_NEG_I64] = 1, [MPLC_OP_EQ_I32] = 1, [MPLC_OP_NE_I32] = 1, [MPLC_OP_LT_I32] = 1,
    [MPLC_OP_LE_I32] = 1, [MPLC_OP_GT_I32] = 1, [MPLC_OP_GE_I32] = 1, [MPLC_OP_LT_U32] = 1,
    [MPLC_OP_LE_U32] = 1, [MPLC_OP_GT_U32] = 1, [MPLC_OP_GE_U32] = 1, [MPLC_OP_EQ_BOOL] = 1,
    [MPLC_OP_EQ_I64] = 1, [MPLC_OP_NE_I64] = 1, [MPLC_OP_LT_I64] = 1, [MPLC_OP_LE_I64] = 1,
    [MPLC_OP_GT_I64] = 1, [MPLC_OP_GE_I64] = 1, [MPLC_OP_LT_U64] = 1, [MPLC_OP_LE_U64] = 1,
    [MPLC_OP_GT_U64] = 1, [MPLC_OP_GE_U64] = 1, [MPLC_OP_EQ_R64] = 1, [MPLC_OP_NE_R64] = 1,
    [MPLC_OP_LT_R64] = 1, [MPLC_OP_LE_R64] = 1, [MPLC_OP_GT_R64] = 1, [MPLC_OP_GE_R64] = 1,
    [MPLC_OP_BAND_I32] = 1, [MPLC_OP_BOR_I32] = 1, [MPLC_OP_BXOR_I32] = 1,
    [MPLC_OP_BNOT_I32] = 1, [MPLC_OP_BAND_I64] = 1, [MPLC_OP_BOR_I64] = 1,
    [MPLC_OP_BXOR_I64] = 1, [MPLC_OP_BNOT_I64] = 1, [MPLC_OP_I32_TO_R64] = 1,
    [MPLC_OP_R64_TO_I32] = 1, [MPLC_OP_RET] = 1,
    [MPLC_OP_PUSH_BOOL] = 2, [MPLC_OP_LOAD_IND] = 2, [MPLC_OP_STORE_IND] = 2, [MPLC_OP_SHL] = 2,
    [MPLC_OP_SHR] = 2, [MPLC_OP_ROL] = 2, [MPLC_OP_ROR] = 2,
    [MPLC_OP_LOAD_IO] = 3, [MPLC_OP_STORE_IO] = 3, [MPLC_OP_CONV] = 3, [MPLC_OP_CALL] = 3,
    [MPLC_OP_CALL_FB] = 3,
    [MPLC_OP_NATIVE] = 4,
    [MPLC_OP_PUSH_I32] = 5, [MPLC_OP_JMP] = 5, [MPLC_OP_JMP_IF] = 5, [MPLC_OP_JMP_IFNOT] = 5,
    [MPLC_OP_READ_FB_FIELD_DYN] = 5, [MPLC_OP_SFC_ENTER] = 5, [MPLC_OP_SFC_EXIT] = 5,
    [MPLC_OP_SFC_ACTION] = 5, [MPLC_OP_SFC_TRANS] = 5,
    [MPLC_OP_LOAD_VAR] = 6, [MPLC_OP_STORE_VAR] = 6, [MPLC_OP_LOAD_INST] = 6,
    [MPLC_OP_STORE_INST] = 6, [MPLC_OP_LOAD_BIT] = 6, [MPLC_OP_STORE_BIT] = 6,
    [MPLC_OP_CALL_NATIVE_FB_DYN] = 7,
    [MPLC_OP_READ_FB_BOOL] = 8,
    [MPLC_OP_PUSH_I64] = 9, [MPLC_OP_PUSH_R64] = 9, [MPLC_OP_READ_FB_FIELD] = 9,
    [MPLC_OP_CALL_NATIVE_FB] = 11,
};

int mplc_vm_operand_size(uint8_t opcode)
{
    return (int)g_operand_size[opcode] - 1;
}

static void push_i32(mplc_vm_t *vm, int32_t v)
{
    if (vm->sp >= (int32_t)MPLC_MAX_STACK_DEPTH) {
        return;
    }
    vm->stack[vm->sp++].i32 = v;
}

static void push_i64(mplc_vm_t *vm, int64_t v)
{
    if (vm->sp >= (int32_t)MPLC_MAX_STACK_DEPTH) {
        return;
    }
    vm->stack[vm->sp++].i64 = v;
}

static void push_r64(mplc_vm_t *vm, double v)
{
    if (vm->sp >= (int32_t)MPLC_MAX_STACK_DEPTH) {
        return;
    }
    vm->stack[vm->sp++].r64 = v;
}

static void push_bool(mplc_vm_t *vm, bool v)
{
    if (vm->sp >= (int32_t)MPLC_MAX_STACK_DEPTH) {
        return;
    }
    vm->stack[vm->sp++].b = v;
}

static int32_t pop_i32(mplc_vm_t *vm)
{
    if (vm->sp <= 0) {
        return 0;
    }
    return vm->stack[--vm->sp].i32;
}

static int64_t pop_i64(mplc_vm_t *vm)
{
    if (vm->sp <= 0) {
        return 0;
    }
    return vm->stack[--vm->sp].i64;
}

static double pop_r64(mplc_vm_t *vm)
{
    if (vm->sp <= 0) {
        return 0.0;
    }
    return vm->stack[--vm->sp].r64;
}

static bool pop_bool(mplc_vm_t *vm)
{
    if (vm->sp <= 0) {
        return false;
    }
    {
        /* Mistyped bytecode can leave any byte here; normalize it. */
        uint8_t raw;
        memcpy(&raw, &vm->stack[--vm->sp].b, sizeof(raw));
        return raw != 0U;
    }
}

/* ---- data segment access (native byte order) ---- */

static bool mem_ok(mplc_vm_t *vm, uint32_t offset, uint32_t size)
{
    return vm->cfg.global_data && offset + size <= vm->cfg.global_size &&
           offset + size >= offset;
}

static void load_typed(mplc_vm_t *vm, uint8_t type, uint32_t off)
{
    switch (type) {
    case MPLC_TYPE_BOOL:
        push_bool(vm, mem_ok(vm, off, 1U) && vm->cfg.global_data[off] != 0U);
        break;
    case MPLC_TYPE_SINT: {
        int8_t v = 0;
        if (mem_ok(vm, off, 1U)) memcpy(&v, vm->cfg.global_data + off, 1U);
        push_i32(vm, (int32_t)v);
        break;
    }
    case MPLC_TYPE_USINT:
    case MPLC_TYPE_BYTE:
    case MPLC_TYPE_CHAR: {
        uint8_t v = 0;
        if (mem_ok(vm, off, 1U)) v = vm->cfg.global_data[off];
        push_i32(vm, (int32_t)v);
        break;
    }
    case MPLC_TYPE_INT: {
        int16_t v = 0;
        if (mem_ok(vm, off, 2U)) memcpy(&v, vm->cfg.global_data + off, 2U);
        push_i32(vm, (int32_t)v);
        break;
    }
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD: {
        uint16_t v = 0;
        if (mem_ok(vm, off, 2U)) memcpy(&v, vm->cfg.global_data + off, 2U);
        push_i32(vm, (int32_t)v);
        break;
    }
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD: {
        int32_t v = 0;
        if (mem_ok(vm, off, 4U)) memcpy(&v, vm->cfg.global_data + off, 4U);
        push_i32(vm, v);
        break;
    }
    case MPLC_TYPE_LINT:
    case MPLC_TYPE_ULINT:
    case MPLC_TYPE_LWORD:
    case MPLC_TYPE_TIME:
    case MPLC_TYPE_DATE:
    case MPLC_TYPE_TOD:
    case MPLC_TYPE_DT: {
        int64_t v = 0;
        if (mem_ok(vm, off, 8U)) memcpy(&v, vm->cfg.global_data + off, 8U);
        push_i64(vm, v);
        break;
    }
    case MPLC_TYPE_REAL: {
        float v = 0.0f;
        if (mem_ok(vm, off, 4U)) memcpy(&v, vm->cfg.global_data + off, 4U);
        push_r64(vm, (double)v);
        break;
    }
    case MPLC_TYPE_LREAL: {
        double v = 0.0;
        if (mem_ok(vm, off, 8U)) memcpy(&v, vm->cfg.global_data + off, 8U);
        push_r64(vm, v);
        break;
    }
    case MPLC_TYPE_STRING:
        /* Strings are accessed by address. */
        push_i32(vm, (int32_t)off);
        break;
    default:
        push_i32(vm, 0);
        break;
    }
}

static void store_typed(mplc_vm_t *vm, uint8_t type, uint32_t off)
{
    switch (type) {
    case MPLC_TYPE_BOOL: {
        bool v = pop_bool(vm);
        if (mem_ok(vm, off, 1U)) vm->cfg.global_data[off] = v ? 1U : 0U;
        break;
    }
    case MPLC_TYPE_SINT:
    case MPLC_TYPE_USINT:
    case MPLC_TYPE_BYTE:
    case MPLC_TYPE_CHAR: {
        uint8_t v = (uint8_t)pop_i32(vm);
        if (mem_ok(vm, off, 1U)) vm->cfg.global_data[off] = v;
        break;
    }
    case MPLC_TYPE_INT:
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD: {
        uint16_t v = (uint16_t)pop_i32(vm);
        if (mem_ok(vm, off, 2U)) memcpy(vm->cfg.global_data + off, &v, 2U);
        break;
    }
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD: {
        int32_t v = pop_i32(vm);
        if (mem_ok(vm, off, 4U)) memcpy(vm->cfg.global_data + off, &v, 4U);
        break;
    }
    case MPLC_TYPE_LINT:
    case MPLC_TYPE_ULINT:
    case MPLC_TYPE_LWORD:
    case MPLC_TYPE_TIME:
    case MPLC_TYPE_DATE:
    case MPLC_TYPE_TOD:
    case MPLC_TYPE_DT: {
        int64_t v = pop_i64(vm);
        if (mem_ok(vm, off, 8U)) memcpy(vm->cfg.global_data + off, &v, 8U);
        break;
    }
    case MPLC_TYPE_REAL: {
        float v = (float)pop_r64(vm);
        if (mem_ok(vm, off, 4U)) memcpy(vm->cfg.global_data + off, &v, 4U);
        break;
    }
    case MPLC_TYPE_LREAL: {
        double v = pop_r64(vm);
        if (mem_ok(vm, off, 8U)) memcpy(vm->cfg.global_data + off, &v, 8U);
        break;
    }
    default:
        (void)pop_i32(vm);
        break;
    }
}

static const mplc_io_entry_t *find_io_slot(mplc_vm_t *vm, uint16_t slot)
{
    if (slot < vm->cfg.io_count) {
        return &vm->cfg.io_map[slot];
    }
    return NULL;
}

static uint16_t read_u16_pc(const uint8_t **pc)
{
    uint16_t v = mplc_read_le16(*pc);
    *pc += sizeof(uint16_t);
    return v;
}

static uint32_t read_u32_pc(const uint8_t **pc)
{
    uint32_t v = mplc_read_le32(*pc);
    *pc += sizeof(uint32_t);
    return v;
}

static int32_t read_i32_pc(const uint8_t **pc)
{
    return (int32_t)read_u32_pc(pc);
}

static int64_t read_i64_pc(const uint8_t **pc)
{
    int64_t v = (int64_t)mplc_read_le64(*pc);
    *pc += sizeof(uint64_t);
    return v;
}

static double read_r64_pc(const uint8_t **pc)
{
    union {
        uint64_t u;
        double d;
    } cvt;
    cvt.u = mplc_read_le64(*pc);
    *pc += sizeof(uint64_t);
    return cvt.d;
}

/* ---- semantic conversion (MPLC_OP_CONV) ---- */

static int64_t mask_to_width(int64_t v, uint32_t bits, bool sign_extend)
{
    if (bits >= 64U) {
        return v;
    }
    uint64_t mask = (1ULL << bits) - 1ULL;
    uint64_t m = (uint64_t)v & mask;
    if (sign_extend && (m & (1ULL << (bits - 1U)))) {
        m |= ~mask;
    }
    return (int64_t)m;
}

static void conv_exec(mplc_vm_t *vm, uint8_t src, uint8_t dst)
{
    mplc_class_t sc = mplc_type_class((mplc_type_t)src);
    mplc_class_t dc = mplc_type_class((mplc_type_t)dst);
    bool have_real = false;
    double rv = 0.0;
    int64_t iv = 0;

    switch (sc) {
    case MPLC_CLASS_BOOL:
        iv = pop_bool(vm) ? 1 : 0;
        break;
    case MPLC_CLASS_I32:
        if (mplc_type_is_signed((mplc_type_t)src)) {
            iv = (int64_t)pop_i32(vm);
        } else {
            iv = (int64_t)(uint32_t)pop_i32(vm);
        }
        break;
    case MPLC_CLASS_I64:
        iv = pop_i64(vm);
        break;
    case MPLC_CLASS_R64:
        rv = pop_r64(vm);
        have_real = true;
        break;
    default:
        iv = (int64_t)pop_i32(vm);
        break;
    }

    switch (dc) {
    case MPLC_CLASS_BOOL:
        push_bool(vm, have_real ? (rv != 0.0) : (iv != 0));
        break;
    case MPLC_CLASS_I32: {
        int64_t v = have_real ? (int64_t)nearbyint(rv) : iv;
        v = mask_to_width(v, mplc_type_bits((mplc_type_t)dst),
                          mplc_type_is_signed((mplc_type_t)dst));
        push_i32(vm, (int32_t)v);
        break;
    }
    case MPLC_CLASS_I64: {
        int64_t v = have_real ? (int64_t)nearbyint(rv) : iv;
        push_i64(vm, v);
        break;
    }
    case MPLC_CLASS_R64:
        if (have_real) {
            if (dst == MPLC_TYPE_REAL) {
                rv = (double)(float)rv;
            }
            push_r64(vm, rv);
        } else if (!mplc_type_is_signed((mplc_type_t)src) &&
                   sc == MPLC_CLASS_I64) {
            push_r64(vm, (double)(uint64_t)iv);
        } else {
            push_r64(vm, (double)iv);
        }
        break;
    default:
        push_i32(vm, (int32_t)iv);
        break;
    }
}

/* ---- string helpers (data segment [u8 len][bytes]) ---- */

static uint8_t *str_at(mplc_vm_t *vm, int32_t addr)
{
    if (addr < 0 || (uint32_t)addr >= vm->cfg.global_size || !vm->cfg.global_data) {
        return NULL;
    }
    return vm->cfg.global_data + addr;
}

/* Length of a string from str_at, clamped to the end of the data segment. */
static uint32_t str_size(mplc_vm_t *vm, const uint8_t *s)
{
    size_t avail;
    if (!s) {
        return 0U;
    }
    avail = vm->cfg.global_size - (size_t)(s - vm->cfg.global_data) - 1U;
    return s[0] > avail ? (uint32_t)avail : s[0];
}

static uint32_t str_len(mplc_vm_t *vm, int32_t addr)
{
    return str_size(vm, str_at(vm, addr));
}

static void str_set(mplc_vm_t *vm, int32_t dst, uint32_t cap,
                    const uint8_t *bytes, uint32_t n)
{
    uint8_t *d = str_at(vm, dst);
    if (!d || cap == 0U) {
        return;
    }
    if (n > cap) {
        n = cap;
    }
    if ((uint32_t)dst + 1U + n > vm->cfg.global_size) {
        n = (uint32_t)(vm->cfg.global_size - (uint32_t)dst - 1U);
    }
    d[0] = (uint8_t)n;
    if (n > 0U && bytes) {
        memmove(d + 1, bytes, n);
    }
}

static void native_exec(mplc_vm_t *vm, uint16_t fn, uint8_t argc)
{
    (void)argc;
    switch (fn) {
    case MPLC_FN_ABS_R64: push_r64(vm, fabs(pop_r64(vm))); break;
    case MPLC_FN_SQRT:    push_r64(vm, sqrt(pop_r64(vm))); break;
    case MPLC_FN_LN:      push_r64(vm, log(pop_r64(vm))); break;
    case MPLC_FN_LOG:     push_r64(vm, log10(pop_r64(vm))); break;
    case MPLC_FN_EXP:     push_r64(vm, exp(pop_r64(vm))); break;
    case MPLC_FN_SIN:     push_r64(vm, sin(pop_r64(vm))); break;
    case MPLC_FN_COS:     push_r64(vm, cos(pop_r64(vm))); break;
    case MPLC_FN_TAN:     push_r64(vm, tan(pop_r64(vm))); break;
    case MPLC_FN_ASIN:    push_r64(vm, asin(pop_r64(vm))); break;
    case MPLC_FN_ACOS:    push_r64(vm, acos(pop_r64(vm))); break;
    case MPLC_FN_ATAN:    push_r64(vm, atan(pop_r64(vm))); break;
    case MPLC_FN_ATAN2: {
        double y = pop_r64(vm);
        double x = pop_r64(vm);
        push_r64(vm, atan2(x, y));
        break;
    }
    case MPLC_FN_EXPT: {
        double e = pop_r64(vm);
        double b = pop_r64(vm);
        push_r64(vm, pow(b, e));
        break;
    }
    case MPLC_FN_ABS_I32: {
        int32_t v = pop_i32(vm);
        push_i32(vm, v < 0 ? (int32_t)(0U - (uint32_t)v) : v);
        break;
    }
    case MPLC_FN_ABS_I64: {
        int64_t v = pop_i64(vm);
        push_i64(vm, v < 0 ? (int64_t)(0U - (uint64_t)v) : v);
        break;
    }
    case MPLC_FN_MIN_I32: {
        int32_t b = pop_i32(vm), a = pop_i32(vm);
        push_i32(vm, a < b ? a : b);
        break;
    }
    case MPLC_FN_MAX_I32: {
        int32_t b = pop_i32(vm), a = pop_i32(vm);
        push_i32(vm, a > b ? a : b);
        break;
    }
    case MPLC_FN_MIN_U32: {
        uint32_t b = (uint32_t)pop_i32(vm), a = (uint32_t)pop_i32(vm);
        push_i32(vm, (int32_t)(a < b ? a : b));
        break;
    }
    case MPLC_FN_MAX_U32: {
        uint32_t b = (uint32_t)pop_i32(vm), a = (uint32_t)pop_i32(vm);
        push_i32(vm, (int32_t)(a > b ? a : b));
        break;
    }
    case MPLC_FN_MIN_I64: {
        int64_t b = pop_i64(vm), a = pop_i64(vm);
        push_i64(vm, a < b ? a : b);
        break;
    }
    case MPLC_FN_MAX_I64: {
        int64_t b = pop_i64(vm), a = pop_i64(vm);
        push_i64(vm, a > b ? a : b);
        break;
    }
    case MPLC_FN_MIN_U64: {
        uint64_t b = (uint64_t)pop_i64(vm), a = (uint64_t)pop_i64(vm);
        push_i64(vm, (int64_t)(a < b ? a : b));
        break;
    }
    case MPLC_FN_MAX_U64: {
        uint64_t b = (uint64_t)pop_i64(vm), a = (uint64_t)pop_i64(vm);
        push_i64(vm, (int64_t)(a > b ? a : b));
        break;
    }
    case MPLC_FN_MIN_R64: {
        double b = pop_r64(vm), a = pop_r64(vm);
        push_r64(vm, a < b ? a : b);
        break;
    }
    case MPLC_FN_MAX_R64: {
        double b = pop_r64(vm), a = pop_r64(vm);
        push_r64(vm, a > b ? a : b);
        break;
    }
    case MPLC_FN_LIMIT_I32: {
        int32_t mx = pop_i32(vm), in = pop_i32(vm), mn = pop_i32(vm);
        push_i32(vm, in < mn ? mn : (in > mx ? mx : in));
        break;
    }
    case MPLC_FN_LIMIT_U32: {
        uint32_t mx = (uint32_t)pop_i32(vm), in = (uint32_t)pop_i32(vm),
                 mn = (uint32_t)pop_i32(vm);
        push_i32(vm, (int32_t)(in < mn ? mn : (in > mx ? mx : in)));
        break;
    }
    case MPLC_FN_LIMIT_I64: {
        int64_t mx = pop_i64(vm), in = pop_i64(vm), mn = pop_i64(vm);
        push_i64(vm, in < mn ? mn : (in > mx ? mx : in));
        break;
    }
    case MPLC_FN_LIMIT_U64: {
        uint64_t mx = (uint64_t)pop_i64(vm), in = (uint64_t)pop_i64(vm),
                 mn = (uint64_t)pop_i64(vm);
        push_i64(vm, (int64_t)(in < mn ? mn : (in > mx ? mx : in)));
        break;
    }
    case MPLC_FN_LIMIT_R64: {
        double mx = pop_r64(vm), in = pop_r64(vm), mn = pop_r64(vm);
        push_r64(vm, in < mn ? mn : (in > mx ? mx : in));
        break;
    }
    case MPLC_FN_TRUNC_I32:
        push_i32(vm, (int32_t)pop_r64(vm));
        break;
    case MPLC_FN_TRUNC_I64:
        push_i64(vm, (int64_t)pop_r64(vm));
        break;

    case MPLC_FN_STR_LEN: {
        int32_t s = pop_i32(vm);
        push_i32(vm, (int32_t)str_len(vm, s));
        break;
    }
    case MPLC_FN_STR_COPY: {
        int32_t src = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        const uint8_t *s = str_at(vm, src);
        str_set(vm, dst, (uint32_t)cap, s ? s + 1 : NULL, str_size(vm, s));
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_CONCAT2: {
        int32_t sb = pop_i32(vm);
        int32_t sa = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        uint8_t tmp[MPLC_STRING_MAX];
        const uint8_t *a = str_at(vm, sa);
        const uint8_t *b = str_at(vm, sb);
        uint32_t la = str_size(vm, a);
        uint32_t lb = str_size(vm, b);
        if (la > MPLC_STRING_MAX) la = MPLC_STRING_MAX;
        if (la + lb > MPLC_STRING_MAX) lb = MPLC_STRING_MAX - la;
        if (a) memcpy(tmp, a + 1, la);
        if (b) memcpy(tmp + la, b + 1, lb);
        str_set(vm, dst, (uint32_t)cap, tmp, la + lb);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_LEFT: {
        int32_t n = pop_i32(vm);
        int32_t src = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        const uint8_t *s = str_at(vm, src);
        uint32_t ls = str_size(vm, s);
        uint32_t take = (n < 0) ? 0U : ((uint32_t)n > ls ? ls : (uint32_t)n);
        str_set(vm, dst, (uint32_t)cap, s ? s + 1 : NULL, take);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_RIGHT: {
        int32_t n = pop_i32(vm);
        int32_t src = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        const uint8_t *s = str_at(vm, src);
        uint32_t ls = str_size(vm, s);
        uint32_t take = (n < 0) ? 0U : ((uint32_t)n > ls ? ls : (uint32_t)n);
        str_set(vm, dst, (uint32_t)cap, s ? s + 1 + (ls - take) : NULL, take);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_MID: {
        int32_t pos = pop_i32(vm); /* 1-based */
        int32_t len = pop_i32(vm);
        int32_t src = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        const uint8_t *s = str_at(vm, src);
        uint32_t ls = str_size(vm, s);
        uint32_t p = (pos < 1) ? 1U : (uint32_t)pos;
        uint32_t take = 0U;
        if (p <= ls && len > 0) {
            take = ls - (p - 1U);
            if ((uint32_t)len < take) take = (uint32_t)len;
        }
        str_set(vm, dst, (uint32_t)cap, s ? s + p : NULL, take);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_INSERT: {
        int32_t pos = pop_i32(vm); /* insert after position P */
        int32_t sb = pop_i32(vm);
        int32_t sa = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        uint8_t tmp[MPLC_STRING_MAX];
        const uint8_t *a = str_at(vm, sa);
        const uint8_t *b = str_at(vm, sb);
        uint32_t la = str_size(vm, a);
        uint32_t lb = str_size(vm, b);
        uint32_t p = (pos < 0) ? 0U : ((uint32_t)pos > la ? la : (uint32_t)pos);
        uint32_t n = 0U;
        if (a) { uint32_t c = p; if (c > MPLC_STRING_MAX) c = MPLC_STRING_MAX;
                 memcpy(tmp, a + 1, c); n = c; }
        if (b && n < MPLC_STRING_MAX) {
            uint32_t c = lb;
            if (n + c > MPLC_STRING_MAX) c = MPLC_STRING_MAX - n;
            memcpy(tmp + n, b + 1, c); n += c;
        }
        if (a && n < MPLC_STRING_MAX) {
            uint32_t c = la - p;
            if (n + c > MPLC_STRING_MAX) c = MPLC_STRING_MAX - n;
            memcpy(tmp + n, a + 1 + p, c); n += c;
        }
        str_set(vm, dst, (uint32_t)cap, tmp, n);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_DELETE: {
        int32_t pos = pop_i32(vm); /* 1-based */
        int32_t len = pop_i32(vm);
        int32_t src = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        uint8_t tmp[MPLC_STRING_MAX];
        const uint8_t *s = str_at(vm, src);
        uint32_t ls = str_size(vm, s);
        uint32_t p = (pos < 1) ? 1U : (uint32_t)pos;
        uint32_t l = (len < 0) ? 0U : (uint32_t)len;
        uint32_t n = 0U;
        if (s) {
            uint32_t head = (p - 1U > ls) ? ls : p - 1U;
            uint32_t tail_start = head + l;
            if (tail_start > ls) tail_start = ls;
            if (head > MPLC_STRING_MAX) head = MPLC_STRING_MAX;
            memcpy(tmp, s + 1, head); n = head;
            if (n + (ls - tail_start) <= MPLC_STRING_MAX) {
                memcpy(tmp + n, s + 1 + tail_start, ls - tail_start);
                n += ls - tail_start;
            }
        }
        str_set(vm, dst, (uint32_t)cap, tmp, n);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_REPLACE: {
        int32_t pos = pop_i32(vm); /* 1-based */
        int32_t len = pop_i32(vm);
        int32_t sb = pop_i32(vm);
        int32_t sa = pop_i32(vm);
        int32_t cap = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        uint8_t tmp[MPLC_STRING_MAX];
        const uint8_t *a = str_at(vm, sa);
        const uint8_t *b = str_at(vm, sb);
        uint32_t la = str_size(vm, a);
        uint32_t lb = str_size(vm, b);
        uint32_t p = (pos < 1) ? 1U : (uint32_t)pos;
        uint32_t l = (len < 0) ? 0U : (uint32_t)len;
        uint32_t n = 0U;
        uint32_t head = (p - 1U > la) ? la : p - 1U;
        uint32_t tail_start = head + l;
        if (tail_start > la) tail_start = la;
        if (a) { uint32_t c = head > MPLC_STRING_MAX ? MPLC_STRING_MAX : head;
                 memcpy(tmp, a + 1, c); n = c; }
        if (b && n < MPLC_STRING_MAX) {
            uint32_t c = lb;
            if (n + c > MPLC_STRING_MAX) c = MPLC_STRING_MAX - n;
            memcpy(tmp + n, b + 1, c); n += c;
        }
        if (a && n < MPLC_STRING_MAX) {
            uint32_t c = la - tail_start;
            if (n + c > MPLC_STRING_MAX) c = MPLC_STRING_MAX - n;
            memcpy(tmp + n, a + 1 + tail_start, c); n += c;
        }
        str_set(vm, dst, (uint32_t)cap, tmp, n);
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_FIND: {
        int32_t sb = pop_i32(vm);
        int32_t sa = pop_i32(vm);
        const uint8_t *a = str_at(vm, sa);
        const uint8_t *b = str_at(vm, sb);
        uint32_t la = str_size(vm, a);
        uint32_t lb = str_size(vm, b);
        int32_t found = 0;
        uint32_t i;
        if (a && b && lb > 0U && lb <= la) {
            for (i = 0; i + lb <= la; i++) {
                if (memcmp(a + 1 + i, b + 1, lb) == 0) {
                    found = (int32_t)(i + 1U);
                    break;
                }
            }
        }
        push_i32(vm, found);
        break;
    }
    case MPLC_FN_MEM_COPY: {
        int32_t size = pop_i32(vm);
        int32_t src = pop_i32(vm);
        int32_t dst = pop_i32(vm);
        if (size > 0 && dst >= 0 && src >= 0 &&
            mem_ok(vm, (uint32_t)dst, (uint32_t)size) &&
            mem_ok(vm, (uint32_t)src, (uint32_t)size)) {
            memmove(vm->cfg.global_data + dst, vm->cfg.global_data + src,
                    (size_t)size);
        }
        push_i32(vm, dst);
        break;
    }
    case MPLC_FN_STR_CMP: {
        int32_t sb = pop_i32(vm);
        int32_t sa = pop_i32(vm);
        const uint8_t *a = str_at(vm, sa);
        const uint8_t *b = str_at(vm, sb);
        uint32_t la = str_size(vm, a);
        uint32_t lb = str_size(vm, b);
        uint32_t n = la < lb ? la : lb;
        int cmp = 0;
        if (a && b) {
            cmp = memcmp(a + 1, b + 1, n);
        }
        if (cmp == 0) {
            cmp = (la < lb) ? -1 : (la > lb ? 1 : 0);
        }
        push_i32(vm, cmp < 0 ? -1 : (cmp > 0 ? 1 : 0));
        break;
    }
    default:
        break;
    }
}

static int exec_native_fb(mplc_vm_t *vm, uint16_t fb_type, int32_t instance_offset,
                          int32_t param_count)
{
    const mplc_fb_vtable_t *vt;
    void *inst;
    int32_t params[8] = {0};
    int32_t i;

    vt = mplc_fb_get_vtable((mplc_native_fb_t)fb_type);
    if (!vt || !vt->cycle) {
        return -1;
    }
    if (!vm->cfg.fb_arena || instance_offset < 0 ||
        vt->instance_size > vm->cfg.fb_arena_size ||
        (uint32_t)instance_offset > vm->cfg.fb_arena_size - vt->instance_size) {
        return -2;
    }
    inst = vm->cfg.fb_arena + instance_offset;
    if (param_count > 8) {
        param_count = 8;
    }
    for (i = param_count - 1; i >= 0; i--) {
        if (mplc_stdlib_param_is_bool((mplc_native_fb_t)fb_type, i)) {
            params[i] = pop_bool(vm) ? 1 : 0;
        } else {
            params[i] = pop_i32(vm);
        }
    }
    vt->cycle(vm, inst, params);
    return 0;
}

static const mplc_pou_desc_t *find_pou(mplc_vm_t *vm, uint16_t pou_id)
{
    uint32_t i;
    for (i = 0; i < vm->cfg.pou_count; i++) {
        if (MPLC_LE16(vm->cfg.pous[i].pou_id) == pou_id) {
            return &vm->cfg.pous[i];
        }
    }
    return NULL;
}

int mplc_vm_create(mplc_vm_t **out_vm, const mplc_vm_config_t *cfg)
{
    mplc_vm_t *vm;
    if (!out_vm || !cfg) {
        return -1;
    }
    vm = (mplc_vm_t *)calloc(1, sizeof(*vm));
    if (!vm) {
        return -2;
    }
    vm->cfg = *cfg;
    *out_vm = vm;
    return 0;
}

void mplc_vm_destroy(mplc_vm_t *vm)
{
    free(vm);
}

void mplc_vm_reset(mplc_vm_t *vm)
{
    if (!vm) {
        return;
    }
    vm->sp = 0;
    vm->fp = 0;
    vm->inst_base = 0U;
    memset(&vm->stats, 0, sizeof(vm->stats));
}

void mplc_vm_get_stats(mplc_vm_t *vm, mplc_vm_stats_t *stats)
{
    if (!vm || !stats) {
        return;
    }
    *stats = vm->stats;
}

int32_t mplc_vm_last_code_offset(const mplc_vm_t *vm)
{
#ifdef MPLC_VM_TRACK_LOCATION
    if (vm && vm->at) {
        return (int32_t)(vm->at - vm->cfg.code_base);
    }
#else
    (void)vm;
#endif
    return -1;
}

void mplc_vm_set_budget(mplc_vm_t *vm, uint32_t instructions)
{
    if (!vm) {
        return;
    }
    vm->budget_limited = instructions != 0U;
    vm->budget = instructions;
}

static bool code_range_ok(const mplc_vm_t *vm, uint32_t offset, uint32_t size)
{
    return offset <= vm->cfg.code_size && size <= vm->cfg.code_size - offset;
}

int mplc_vm_run_pou(mplc_vm_t *vm, uint16_t pou_id, uint32_t code_offset, uint32_t code_size)
{
    const uint8_t *pc;
    const uint8_t *end;
    uint32_t cur_code_offset;

    if (!vm || !vm->cfg.code_base) {
        return MPLC_VM_ERR_ARG;
    }
    if (!code_range_ok(vm, code_offset, code_size)) {
        return MPLC_VM_ERR_CODE_BOUNDS;
    }

    vm->current_pou = pou_id;
    vm->sp = 0;
    vm->fp = 0;
    vm->inst_base = 0U;
    cur_code_offset = code_offset;
    pc = vm->cfg.code_base + code_offset;
    end = pc + code_size;

    while (pc < end) {
        mplc_opcode_t op;
        uint8_t operand_size;

#ifdef MPLC_VM_TRACK_LOCATION
        vm->at = pc;
#endif
        if (vm->budget_limited) {
            if (vm->budget == 0U) {
                return MPLC_VM_ERR_BUDGET;
            }
            vm->budget--;
        }
        operand_size = g_operand_size[*pc];
        if (operand_size == 0U) {
            return MPLC_VM_ERR_OPCODE;
        }
        op = (mplc_opcode_t)*pc++;
        if ((size_t)(end - pc) < (size_t)operand_size - 1U) {
            return MPLC_VM_ERR_CODE_BOUNDS;
        }
        vm->stats.instructions_executed++;

        switch (op) {
        case MPLC_OP_NOP:
            break;

        case MPLC_OP_PUSH_BOOL: {
            bool v = *pc++ != 0U;
            push_bool(vm, v);
            break;
        }
        case MPLC_OP_PUSH_I32: {
            int32_t v = read_i32_pc(&pc);
            push_i32(vm, v);
            break;
        }
        case MPLC_OP_PUSH_I64: {
            int64_t v = read_i64_pc(&pc);
            push_i64(vm, v);
            break;
        }
        case MPLC_OP_PUSH_R64: {
            double v = read_r64_pc(&pc);
            push_r64(vm, v);
            break;
        }
        case MPLC_OP_DUP:
            if (vm->sp > 0 && vm->sp < (int32_t)MPLC_MAX_STACK_DEPTH) {
                vm->stack[vm->sp] = vm->stack[vm->sp - 1];
                vm->sp++;
            }
            break;
        case MPLC_OP_DROP:
            if (vm->sp > 0) {
                vm->sp--;
            }
            break;
        case MPLC_OP_PUSH_BASE:
            push_i32(vm, (int32_t)vm->inst_base);
            break;

        case MPLC_OP_LOAD_VAR: {
            uint8_t type = *pc++;
            uint32_t off = read_u32_pc(&pc);
            load_typed(vm, type, off);
            break;
        }
        case MPLC_OP_STORE_VAR: {
            uint8_t type = *pc++;
            uint32_t off = read_u32_pc(&pc);
            store_typed(vm, type, off);
            break;
        }
        case MPLC_OP_LOAD_INST: {
            uint8_t type = *pc++;
            uint32_t off = read_u32_pc(&pc);
            load_typed(vm, type, vm->inst_base + off);
            break;
        }
        case MPLC_OP_STORE_INST: {
            uint8_t type = *pc++;
            uint32_t off = read_u32_pc(&pc);
            store_typed(vm, type, vm->inst_base + off);
            break;
        }
        case MPLC_OP_LOAD_IND: {
            uint8_t type = *pc++;
            int32_t addr = pop_i32(vm);
            load_typed(vm, type, (uint32_t)addr);
            break;
        }
        case MPLC_OP_STORE_IND: {
            uint8_t type = *pc++;
            int32_t addr = pop_i32(vm);
            store_typed(vm, type, (uint32_t)addr);
            break;
        }
        case MPLC_OP_LOAD_BIT: {
            uint32_t off = read_u32_pc(&pc);
            uint8_t bit = *pc++;
            bool v = bit < 8U && mem_ok(vm, off, 1U) &&
                     (vm->cfg.global_data[off] & (uint8_t)(1U << bit)) != 0U;
            push_bool(vm, v);
            break;
        }
        case MPLC_OP_STORE_BIT: {
            uint32_t off = read_u32_pc(&pc);
            uint8_t bit = *pc++;
            bool v = pop_bool(vm);
            if (bit < 8U && mem_ok(vm, off, 1U)) {
                if (v) {
                    vm->cfg.global_data[off] |= (uint8_t)(1U << bit);
                } else {
                    vm->cfg.global_data[off] &= (uint8_t)~(1U << bit);
                }
            }
            break;
        }
        case MPLC_OP_LOAD_IO: {
            uint16_t slot = read_u16_pc(&pc);
            const mplc_io_entry_t *entry = find_io_slot(vm, slot);
            if (!entry) {
                push_i32(vm, 0);
            } else {
                load_typed(vm, entry->type, MPLC_LE32(entry->data_offset));
            }
            break;
        }
        case MPLC_OP_STORE_IO: {
            uint16_t slot = read_u16_pc(&pc);
            const mplc_io_entry_t *entry = find_io_slot(vm, slot);
            if (entry) {
                store_typed(vm, entry->type, MPLC_LE32(entry->data_offset));
            } else if (vm->sp > 0) {
                vm->sp--;
            }
            break;
        }

        case MPLC_OP_AND: {
            /* both operands must be popped: && would short-circuit */
            bool b = pop_bool(vm);
            bool a = pop_bool(vm);
            push_bool(vm, a && b);
            break;
        }
        case MPLC_OP_OR: {
            bool b = pop_bool(vm);
            bool a = pop_bool(vm);
            push_bool(vm, a || b);
            break;
        }
        case MPLC_OP_XOR: {
            bool b = pop_bool(vm);
            bool a = pop_bool(vm);
            push_bool(vm, a ^ b);
            break;
        }
        case MPLC_OP_NOT:
            push_bool(vm, !pop_bool(vm));
            break;

        case MPLC_OP_ADD_I32:
            push_i32(vm, (int32_t)((uint32_t)pop_i32(vm) + (uint32_t)pop_i32(vm)));
            break;
        case MPLC_OP_SUB_I32:
            { int32_t b = pop_i32(vm); push_i32(vm, (int32_t)((uint32_t)pop_i32(vm) - (uint32_t)b)); }
            break;
        case MPLC_OP_MUL_I32:
            push_i32(vm, (int32_t)((uint32_t)pop_i32(vm) * (uint32_t)pop_i32(vm)));
            break;
        case MPLC_OP_DIV_I32:
            { int32_t b = pop_i32(vm); int32_t a = pop_i32(vm); push_i32(vm, b == -1 ? (int32_t)(0U - (uint32_t)a) : (b ? a / b : 0)); }
            break;
        case MPLC_OP_MOD_I32:
            { int32_t b = pop_i32(vm); int32_t a = pop_i32(vm); push_i32(vm, (b && b != -1) ? a % b : 0); }
            break;
        case MPLC_OP_DIV_U32:
            { uint32_t b = (uint32_t)pop_i32(vm); uint32_t a = (uint32_t)pop_i32(vm);
              push_i32(vm, (int32_t)(b ? a / b : 0U)); }
            break;
        case MPLC_OP_MOD_U32:
            { uint32_t b = (uint32_t)pop_i32(vm); uint32_t a = (uint32_t)pop_i32(vm);
              push_i32(vm, (int32_t)(b ? a % b : 0U)); }
            break;
        case MPLC_OP_NEG_I32:
            push_i32(vm, (int32_t)(0U - (uint32_t)pop_i32(vm)));
            break;
        case MPLC_OP_ADD_R64:
            push_r64(vm, pop_r64(vm) + pop_r64(vm));
            break;
        case MPLC_OP_SUB_R64:
            { double b = pop_r64(vm); push_r64(vm, pop_r64(vm) - b); }
            break;
        case MPLC_OP_MUL_R64:
            push_r64(vm, pop_r64(vm) * pop_r64(vm));
            break;
        case MPLC_OP_DIV_R64:
            { double b = pop_r64(vm); double a = pop_r64(vm); push_r64(vm, b ? a / b : 0.0); }
            break;
        case MPLC_OP_NEG_R64:
            push_r64(vm, -pop_r64(vm));
            break;

        case MPLC_OP_ADD_I64:
            push_i64(vm, (int64_t)((uint64_t)pop_i64(vm) + (uint64_t)pop_i64(vm)));
            break;
        case MPLC_OP_SUB_I64:
            { int64_t b = pop_i64(vm); push_i64(vm, (int64_t)((uint64_t)pop_i64(vm) - (uint64_t)b)); }
            break;
        case MPLC_OP_MUL_I64:
            push_i64(vm, (int64_t)((uint64_t)pop_i64(vm) * (uint64_t)pop_i64(vm)));
            break;
        case MPLC_OP_DIV_I64:
            { int64_t b = pop_i64(vm); int64_t a = pop_i64(vm); push_i64(vm, b == -1 ? (int64_t)(0U - (uint64_t)a) : (b ? a / b : 0)); }
            break;
        case MPLC_OP_MOD_I64:
            { int64_t b = pop_i64(vm); int64_t a = pop_i64(vm); push_i64(vm, (b && b != -1) ? a % b : 0); }
            break;
        case MPLC_OP_DIV_U64:
            { uint64_t b = (uint64_t)pop_i64(vm); uint64_t a = (uint64_t)pop_i64(vm);
              push_i64(vm, (int64_t)(b ? a / b : 0U)); }
            break;
        case MPLC_OP_MOD_U64:
            { uint64_t b = (uint64_t)pop_i64(vm); uint64_t a = (uint64_t)pop_i64(vm);
              push_i64(vm, (int64_t)(b ? a % b : 0U)); }
            break;
        case MPLC_OP_NEG_I64:
            push_i64(vm, (int64_t)(0U - (uint64_t)pop_i64(vm)));
            break;

        case MPLC_OP_EQ_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) == right);
            break;
        }
        case MPLC_OP_NE_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) != right);
            break;
        }
        case MPLC_OP_LT_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) < right);
            break;
        }
        case MPLC_OP_LE_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) <= right);
            break;
        }
        case MPLC_OP_GT_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) > right);
            break;
        }
        case MPLC_OP_GE_I32: {
            int32_t right = pop_i32(vm);
            push_bool(vm, pop_i32(vm) >= right);
            break;
        }
        case MPLC_OP_LT_U32: {
            uint32_t right = (uint32_t)pop_i32(vm);
            push_bool(vm, (uint32_t)pop_i32(vm) < right);
            break;
        }
        case MPLC_OP_LE_U32: {
            uint32_t right = (uint32_t)pop_i32(vm);
            push_bool(vm, (uint32_t)pop_i32(vm) <= right);
            break;
        }
        case MPLC_OP_GT_U32: {
            uint32_t right = (uint32_t)pop_i32(vm);
            push_bool(vm, (uint32_t)pop_i32(vm) > right);
            break;
        }
        case MPLC_OP_GE_U32: {
            uint32_t right = (uint32_t)pop_i32(vm);
            push_bool(vm, (uint32_t)pop_i32(vm) >= right);
            break;
        }
        case MPLC_OP_EQ_BOOL:
            push_bool(vm, pop_bool(vm) == pop_bool(vm));
            break;

        case MPLC_OP_EQ_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) == right);
            break;
        }
        case MPLC_OP_NE_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) != right);
            break;
        }
        case MPLC_OP_LT_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) < right);
            break;
        }
        case MPLC_OP_LE_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) <= right);
            break;
        }
        case MPLC_OP_GT_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) > right);
            break;
        }
        case MPLC_OP_GE_I64: {
            int64_t right = pop_i64(vm);
            push_bool(vm, pop_i64(vm) >= right);
            break;
        }
        case MPLC_OP_LT_U64: {
            uint64_t right = (uint64_t)pop_i64(vm);
            push_bool(vm, (uint64_t)pop_i64(vm) < right);
            break;
        }
        case MPLC_OP_LE_U64: {
            uint64_t right = (uint64_t)pop_i64(vm);
            push_bool(vm, (uint64_t)pop_i64(vm) <= right);
            break;
        }
        case MPLC_OP_GT_U64: {
            uint64_t right = (uint64_t)pop_i64(vm);
            push_bool(vm, (uint64_t)pop_i64(vm) > right);
            break;
        }
        case MPLC_OP_GE_U64: {
            uint64_t right = (uint64_t)pop_i64(vm);
            push_bool(vm, (uint64_t)pop_i64(vm) >= right);
            break;
        }

        case MPLC_OP_EQ_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) == right);
            break;
        }
        case MPLC_OP_NE_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) != right);
            break;
        }
        case MPLC_OP_LT_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) < right);
            break;
        }
        case MPLC_OP_LE_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) <= right);
            break;
        }
        case MPLC_OP_GT_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) > right);
            break;
        }
        case MPLC_OP_GE_R64: {
            double right = pop_r64(vm);
            push_bool(vm, pop_r64(vm) >= right);
            break;
        }

        case MPLC_OP_BAND_I32:
            push_i32(vm, pop_i32(vm) & pop_i32(vm));
            break;
        case MPLC_OP_BOR_I32:
            push_i32(vm, pop_i32(vm) | pop_i32(vm));
            break;
        case MPLC_OP_BXOR_I32:
            push_i32(vm, pop_i32(vm) ^ pop_i32(vm));
            break;
        case MPLC_OP_BNOT_I32:
            push_i32(vm, ~pop_i32(vm));
            break;
        case MPLC_OP_BAND_I64:
            push_i64(vm, pop_i64(vm) & pop_i64(vm));
            break;
        case MPLC_OP_BOR_I64:
            push_i64(vm, pop_i64(vm) | pop_i64(vm));
            break;
        case MPLC_OP_BXOR_I64:
            push_i64(vm, pop_i64(vm) ^ pop_i64(vm));
            break;
        case MPLC_OP_BNOT_I64:
            push_i64(vm, ~pop_i64(vm));
            break;

        case MPLC_OP_SHL:
        case MPLC_OP_SHR:
        case MPLC_OP_ROL:
        case MPLC_OP_ROR: {
            uint8_t width = *pc++;
            if (width == 0U) {
                return MPLC_VM_ERR_OPCODE;
            }
            if (width > 32U) {
                uint64_t n = (uint64_t)pop_i64(vm);
                uint64_t v = (uint64_t)pop_i64(vm);
                n &= 63U;
                if (op == MPLC_OP_SHL) {
                    v = n >= 64U ? 0U : v << n;
                } else if (op == MPLC_OP_SHR) {
                    v = n >= 64U ? 0U : v >> n;
                } else if (op == MPLC_OP_ROL) {
                    v = n == 0U ? v : ((v << n) | (v >> (64U - n)));
                } else {
                    v = n == 0U ? v : ((v >> n) | (v << (64U - n)));
                }
                push_i64(vm, (int64_t)v);
            } else {
                uint32_t n = (uint32_t)pop_i32(vm);
                uint32_t v = (uint32_t)pop_i32(vm);
                uint32_t mask = width >= 32U ? 0xFFFFFFFFU
                                             : ((1U << width) - 1U);
                v &= mask;
                if (op == MPLC_OP_SHL) {
                    v = n >= width ? 0U : (v << n) & mask;
                } else if (op == MPLC_OP_SHR) {
                    v = n >= width ? 0U : v >> n;
                } else if (op == MPLC_OP_ROL) {
                    n %= width;
                    v = n == 0U ? v : (((v << n) | (v >> (width - n))) & mask);
                } else {
                    n %= width;
                    v = n == 0U ? v : (((v >> n) | (v << (width - n))) & mask);
                }
                push_i32(vm, (int32_t)v);
            }
            break;
        }

        case MPLC_OP_I32_TO_R64:
            push_r64(vm, (double)pop_i32(vm));
            break;
        case MPLC_OP_R64_TO_I32:
            push_i32(vm, (int32_t)pop_r64(vm));
            break;
        case MPLC_OP_CONV: {
            uint8_t src = *pc++;
            uint8_t dst = *pc++;
            conv_exec(vm, src, dst);
            break;
        }

        case MPLC_OP_NATIVE: {
            uint16_t fn = read_u16_pc(&pc);
            uint8_t argc = *pc++;
            native_exec(vm, fn, argc);
            break;
        }

        case MPLC_OP_JMP: {
            uint32_t target = read_u32_pc(&pc);
            if (target > (uint32_t)(end - (vm->cfg.code_base + cur_code_offset))) {
                return MPLC_VM_ERR_CODE_BOUNDS;
            }
            pc = vm->cfg.code_base + cur_code_offset + target;
            break;
        }
        case MPLC_OP_JMP_IF: {
            uint32_t target = read_u32_pc(&pc);
            if (pop_bool(vm)) {
                if (target > (uint32_t)(end - (vm->cfg.code_base + cur_code_offset))) {
                    return MPLC_VM_ERR_CODE_BOUNDS;
                }
                pc = vm->cfg.code_base + cur_code_offset + target;
            }
            break;
        }
        case MPLC_OP_JMP_IFNOT: {
            uint32_t target = read_u32_pc(&pc);
            if (!pop_bool(vm)) {
                if (target > (uint32_t)(end - (vm->cfg.code_base + cur_code_offset))) {
                    return MPLC_VM_ERR_CODE_BOUNDS;
                }
                pc = vm->cfg.code_base + cur_code_offset + target;
            }
            break;
        }
        case MPLC_OP_CALL:
        case MPLC_OP_CALL_FB: {
            uint16_t target_pou = read_u16_pc(&pc);
            uint32_t new_base = vm->inst_base;
            const mplc_pou_desc_t *callee;
            if (op == MPLC_OP_CALL_FB) {
                new_base = (uint32_t)pop_i32(vm);
            }
            callee = find_pou(vm, target_pou);
            if (!callee || vm->fp >= (int32_t)MPLC_MAX_CALL_DEPTH) {
                return MPLC_VM_ERR_CALL;
            }
            if (!code_range_ok(vm, MPLC_LE32(callee->code_offset),
                               MPLC_LE32(callee->code_size))) {
                return MPLC_VM_ERR_CODE_BOUNDS;
            }
            vm->frames[vm->fp].ret_pc = pc;
            vm->frames[vm->fp].ret_end = end;
            vm->frames[vm->fp].ret_code_offset = cur_code_offset;
            vm->frames[vm->fp].ret_inst_base = vm->inst_base;
            vm->frames[vm->fp].ret_pou = vm->current_pou;
            vm->fp++;
            if ((uint32_t)vm->fp > vm->stats.call_depth) {
                vm->stats.call_depth = (uint32_t)vm->fp;
            }
            cur_code_offset = MPLC_LE32(callee->code_offset);
            pc = vm->cfg.code_base + cur_code_offset;
            end = pc + MPLC_LE32(callee->code_size);
            vm->inst_base = new_base;
            vm->current_pou = target_pou;
            break;
        }
        case MPLC_OP_CALL_NATIVE_FB: {
            uint16_t fb_type = read_u16_pc(&pc);
            int32_t inst_off = read_i32_pc(&pc);
            int32_t param_count = read_i32_pc(&pc);
            if (exec_native_fb(vm, fb_type, inst_off, param_count) != 0) {
                return MPLC_VM_ERR_NATIVE_FB;
            }
            break;
        }
        case MPLC_OP_CALL_NATIVE_FB_DYN: {
            uint16_t fb_type = read_u16_pc(&pc);
            int32_t param_count = read_i32_pc(&pc);
            int32_t inst_off = pop_i32(vm);
            if (exec_native_fb(vm, fb_type, inst_off, param_count) != 0) {
                return MPLC_VM_ERR_NATIVE_FB;
            }
            break;
        }
        case MPLC_OP_READ_FB_FIELD_DYN: {
            uint16_t fb_type = read_u16_pc(&pc);
            uint8_t field = *pc++;
            uint8_t type = *pc++;
            int32_t inst_off = pop_i32(vm);
            uint32_t field_off = mplc_fb_field_offset((mplc_native_fb_t)fb_type, field);
            if (type == MPLC_TYPE_BOOL) {
                bool val = false;
                if (vm->cfg.fb_arena && inst_off >= 0 &&
                    (uint32_t)inst_off + field_off < vm->cfg.fb_arena_size) {
                    val = vm->cfg.fb_arena[inst_off + field_off] != 0U;
                }
                push_bool(vm, val);
            } else {
                int32_t val = 0;
                if (vm->cfg.fb_arena && inst_off >= 0 &&
                    (uint32_t)inst_off + field_off + 4U <= vm->cfg.fb_arena_size) {
                    memcpy(&val, vm->cfg.fb_arena + inst_off + field_off, 4U);
                }
                push_i32(vm, val);
            }
            break;
        }
        case MPLC_OP_READ_FB_BOOL: {
            uint16_t fb_type = read_u16_pc(&pc);
            int32_t inst_off = read_i32_pc(&pc);
            uint8_t out_idx = *pc++;
            uint32_t field_off = mplc_fb_bool_output_offset((mplc_native_fb_t)fb_type, out_idx);
            bool val = false;
            if (vm->cfg.fb_arena && inst_off >= 0 &&
                (uint32_t)inst_off + field_off < vm->cfg.fb_arena_size) {
                val = vm->cfg.fb_arena[inst_off + field_off] != 0U;
            }
            push_bool(vm, val);
            break;
        }
        case MPLC_OP_READ_FB_FIELD: {
            uint16_t fb_type = read_u16_pc(&pc);
            int32_t inst_off = read_i32_pc(&pc);
            uint8_t field = *pc++;
            uint8_t type = *pc++;
            uint32_t field_off = mplc_fb_field_offset((mplc_native_fb_t)fb_type, field);
            if (type == MPLC_TYPE_BOOL) {
                bool val = false;
                if (vm->cfg.fb_arena && inst_off >= 0 &&
                    (uint32_t)inst_off + field_off < vm->cfg.fb_arena_size) {
                    val = vm->cfg.fb_arena[inst_off + field_off] != 0U;
                }
                push_bool(vm, val);
            } else {
                int32_t val = 0;
                if (vm->cfg.fb_arena && inst_off >= 0 &&
                    (uint32_t)inst_off + field_off + 4U <= vm->cfg.fb_arena_size) {
                    memcpy(&val, vm->cfg.fb_arena + inst_off + field_off, 4U);
                }
                push_i32(vm, val);
            }
            break;
        }
        case MPLC_OP_RET:
            if (vm->fp > 0) {
                vm->fp--;
                pc = vm->frames[vm->fp].ret_pc;
                end = vm->frames[vm->fp].ret_end;
                cur_code_offset = vm->frames[vm->fp].ret_code_offset;
                vm->inst_base = vm->frames[vm->fp].ret_inst_base;
                vm->current_pou = vm->frames[vm->fp].ret_pou;
                break;
            }
            return 0;

        case MPLC_OP_SFC_ENTER:
        case MPLC_OP_SFC_EXIT:
        case MPLC_OP_SFC_ACTION:
        case MPLC_OP_SFC_TRANS:
            pc += 4;
            break;

        default:
            return MPLC_VM_ERR_OPCODE;
        }
    }

    return MPLC_VM_OK;
}
