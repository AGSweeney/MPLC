/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_ABI_H
#define MPLC_ABI_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MPLC_MAGIC           0x434C504DU /* 'MPLC' little-endian */
#define MPLC_ABI_VERSION     2U
#define MPLC_MAX_STACK_DEPTH 64U
#define MPLC_MAX_CALL_DEPTH  32U
#define MPLC_MAX_POUS        256U
#define MPLC_MAX_TASKS       32U
#define MPLC_MAX_IO_CHANNELS 4096U
#define MPLC_STRING_MAX      256U
#define MPLC_STRING_DEFAULT_LEN 80U

typedef enum {
    MPLC_SECTION_HEADER = 0,
    MPLC_SECTION_CODE   = 1,
    MPLC_SECTION_DATA   = 2,
    MPLC_SECTION_SYMTAB = 3,
    MPLC_SECTION_IOMAP  = 4,
    MPLC_SECTION_FBINST = 5,
    MPLC_SECTION_TASKS  = 6,
    MPLC_SECTION_RELOC  = 7,
    MPLC_SECTION_SFC    = 8,
    MPLC_SECTION_RETAIN = 9
} mplc_section_type_t;

typedef enum {
    MPLC_TYPE_BOOL  = 0,
    MPLC_TYPE_SINT  = 1,
    MPLC_TYPE_INT   = 2,
    MPLC_TYPE_DINT  = 3,
    MPLC_TYPE_LINT  = 4,
    MPLC_TYPE_USINT = 5,
    MPLC_TYPE_UINT  = 6,
    MPLC_TYPE_UDINT = 7,
    MPLC_TYPE_ULINT = 8,
    MPLC_TYPE_REAL  = 9,
    MPLC_TYPE_LREAL = 10,
    MPLC_TYPE_BYTE  = 11,
    MPLC_TYPE_WORD  = 12,
    MPLC_TYPE_DWORD = 13,
    MPLC_TYPE_LWORD = 14,
    MPLC_TYPE_TIME  = 15,   /* int64 milliseconds */
    MPLC_TYPE_STRING = 16,  /* [u8 length][bytes], capacity from declaration */
    MPLC_TYPE_DATE  = 17,   /* int64 milliseconds since 1970-01-01 */
    MPLC_TYPE_TOD   = 18,   /* int64 milliseconds since midnight */
    MPLC_TYPE_DT    = 19,   /* int64 milliseconds since 1970-01-01T00:00 */
    MPLC_TYPE_CHAR  = 20,   /* single byte character */
    MPLC_TYPE_COUNT = 21
} mplc_type_t;

/* Runtime value class: how a value of a given type lives on the VM stack. */
typedef enum {
    MPLC_CLASS_BOOL = 0,
    MPLC_CLASS_I32  = 1,
    MPLC_CLASS_I64  = 2,
    MPLC_CLASS_R64  = 3,
    MPLC_CLASS_STR  = 4  /* i32 data-segment address of [u8 len][bytes] */
} mplc_class_t;

static inline mplc_class_t mplc_type_class(mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_BOOL:
        return MPLC_CLASS_BOOL;
    case MPLC_TYPE_REAL:
    case MPLC_TYPE_LREAL:
        return MPLC_CLASS_R64;
    case MPLC_TYPE_LINT:
    case MPLC_TYPE_ULINT:
    case MPLC_TYPE_LWORD:
    case MPLC_TYPE_TIME:
    case MPLC_TYPE_DATE:
    case MPLC_TYPE_TOD:
    case MPLC_TYPE_DT:
        return MPLC_CLASS_I64;
    case MPLC_TYPE_STRING:
        return MPLC_CLASS_STR;
    default:
        return MPLC_CLASS_I32;
    }
}

static inline bool mplc_type_is_signed(mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_SINT:
    case MPLC_TYPE_INT:
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_LINT:
    case MPLC_TYPE_TIME:
    case MPLC_TYPE_DATE:
    case MPLC_TYPE_TOD:
    case MPLC_TYPE_DT:
        return true;
    default:
        return false;
    }
}

static inline uint32_t mplc_type_bits(mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_BOOL:
        return 1U;
    case MPLC_TYPE_SINT:
    case MPLC_TYPE_USINT:
    case MPLC_TYPE_BYTE:
    case MPLC_TYPE_CHAR:
        return 8U;
    case MPLC_TYPE_INT:
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD:
        return 16U;
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD:
    case MPLC_TYPE_REAL:
        return 32U;
    default:
        return 64U;
    }
}

/* Storage size in the data segment (STRING size depends on capacity). */
static inline uint32_t mplc_type_mem_size(mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_BOOL:
    case MPLC_TYPE_SINT:
    case MPLC_TYPE_USINT:
    case MPLC_TYPE_BYTE:
    case MPLC_TYPE_CHAR:
        return 1U;
    case MPLC_TYPE_INT:
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD:
        return 2U;
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD:
    case MPLC_TYPE_REAL:
        return 4U;
    case MPLC_TYPE_STRING:
        return 0U;
    default:
        return 8U;
    }
}

typedef enum {
    MPLC_IO_IN  = 0,
    MPLC_IO_OUT = 1,
    MPLC_IO_MEM = 2
} mplc_io_direction_t;

typedef enum {
    MPLC_POU_PROGRAM        = 0,
    MPLC_POU_FUNCTION       = 1,
    MPLC_POU_FUNCTION_BLOCK = 2
} mplc_pou_kind_t;

/* mplc_pou_desc_t.flags bits */
#define MPLC_POU_FLAG_INIT 0x01U /* run once after load (variable initializers) */

typedef enum {
    MPLC_OP_NOP = 0,

    /* Stack literals */
    MPLC_OP_PUSH_BOOL  = 1,
    MPLC_OP_PUSH_I32   = 2,
    MPLC_OP_PUSH_R64   = 3,
    MPLC_OP_PUSH_I64   = 4,

    /* Stack manipulation */
    MPLC_OP_DUP  = 5,
    MPLC_OP_DROP = 6,

    /* Memory (absolute data-segment offsets) */
    MPLC_OP_LOAD_VAR   = 10,
    MPLC_OP_STORE_VAR  = 11,
    MPLC_OP_LOAD_IO    = 12,
    MPLC_OP_STORE_IO   = 13,
    /* Instance-relative access (offset += current instance base) */
    MPLC_OP_LOAD_INST  = 14,
    MPLC_OP_STORE_INST = 15,
    /* Indirect access: absolute address popped from stack (i32) */
    MPLC_OP_LOAD_IND   = 16,
    MPLC_OP_STORE_IND  = 17,
    /* Bit access within a byte: operands u32 offset, u8 bit */
    MPLC_OP_LOAD_BIT   = 18,
    MPLC_OP_STORE_BIT  = 19,

    /* Boolean logic */
    MPLC_OP_AND = 20,
    MPLC_OP_OR  = 21,
    MPLC_OP_XOR = 22,
    MPLC_OP_NOT = 23,
    /* Push current instance base as i32 (for nested FB address computation) */
    MPLC_OP_PUSH_BASE = 24,

    /* Arithmetic */
    MPLC_OP_ADD_I32 = 30,
    MPLC_OP_SUB_I32 = 31,
    MPLC_OP_MUL_I32 = 32,
    MPLC_OP_DIV_I32 = 33,
    MPLC_OP_ADD_R64 = 34,
    MPLC_OP_SUB_R64 = 35,
    MPLC_OP_MUL_R64 = 36,
    MPLC_OP_DIV_R64 = 37,
    MPLC_OP_MOD_I32 = 38,
    MPLC_OP_NEG_I32 = 39,

    /* Compare (i32) */
    MPLC_OP_EQ_I32 = 40,
    MPLC_OP_NE_I32 = 41,
    MPLC_OP_LT_I32 = 42,
    MPLC_OP_LE_I32 = 43,
    MPLC_OP_GT_I32 = 44,
    MPLC_OP_GE_I32 = 45,
    MPLC_OP_EQ_BOOL = 46,
    MPLC_OP_LT_U32 = 47,
    MPLC_OP_LE_U32 = 48,
    MPLC_OP_GT_U32 = 49,

    /* Control flow */
    MPLC_OP_JMP      = 50,
    MPLC_OP_JMP_IF   = 51,
    MPLC_OP_JMP_IFNOT = 52,
    MPLC_OP_CALL     = 53, /* u16 pou_id: call FUNCTION/PROGRAM POU */
    MPLC_OP_CALL_NATIVE_FB = 54,
    MPLC_OP_RET      = 55,
    MPLC_OP_READ_FB_BOOL = 56,
    MPLC_OP_CALL_FB  = 57, /* u16 pou_id: pop i32 instance base, call FB body */
    MPLC_OP_READ_FB_FIELD = 58, /* u16 fb_type, i32 inst_off, u8 field, u8 type */
    MPLC_OP_GE_U32   = 59,

    /* Cast / convert */
    MPLC_OP_I32_TO_R64 = 60,
    MPLC_OP_R64_TO_I32 = 61,
    MPLC_OP_CONV       = 62, /* u8 src_type, u8 dst_type: full semantic conversion */

    /* Unsigned / 64-bit division */
    MPLC_OP_DIV_U32 = 63,
    MPLC_OP_MOD_U32 = 64,
    MPLC_OP_NEG_R64 = 65,

    /* Native FB access with dynamic instance offset (popped from stack) */
    MPLC_OP_CALL_NATIVE_FB_DYN = 66, /* u16 fb_type, i32 argc; stack: params..., inst_off */
    MPLC_OP_READ_FB_FIELD_DYN  = 67, /* u16 fb_type, u8 field, u8 type; stack: inst_off */

    /* SFC */
    MPLC_OP_SFC_ENTER  = 70,
    MPLC_OP_SFC_EXIT   = 71,
    MPLC_OP_SFC_ACTION = 72,
    MPLC_OP_SFC_TRANS  = 73,

    /* 64-bit integer arithmetic */
    MPLC_OP_ADD_I64 = 80,
    MPLC_OP_SUB_I64 = 81,
    MPLC_OP_MUL_I64 = 82,
    MPLC_OP_DIV_I64 = 83,
    MPLC_OP_MOD_I64 = 84,
    MPLC_OP_DIV_U64 = 85,
    MPLC_OP_MOD_U64 = 86,
    MPLC_OP_NEG_I64 = 87,

    /* Compare (i64 / u64) */
    MPLC_OP_EQ_I64 = 90,
    MPLC_OP_NE_I64 = 91,
    MPLC_OP_LT_I64 = 92,
    MPLC_OP_LE_I64 = 93,
    MPLC_OP_GT_I64 = 94,
    MPLC_OP_GE_I64 = 95,
    MPLC_OP_LT_U64 = 96,
    MPLC_OP_LE_U64 = 97,
    MPLC_OP_GT_U64 = 98,
    MPLC_OP_GE_U64 = 99,

    /* Compare (r64) */
    MPLC_OP_EQ_R64 = 100,
    MPLC_OP_NE_R64 = 101,
    MPLC_OP_LT_R64 = 102,
    MPLC_OP_LE_R64 = 103,
    MPLC_OP_GT_R64 = 104,
    MPLC_OP_GE_R64 = 105,

    /* Bitwise (i32 / i64) */
    MPLC_OP_BAND_I32 = 110,
    MPLC_OP_BOR_I32  = 111,
    MPLC_OP_BXOR_I32 = 112,
    MPLC_OP_BNOT_I32 = 113,
    MPLC_OP_BAND_I64 = 114,
    MPLC_OP_BOR_I64  = 115,
    MPLC_OP_BXOR_I64 = 116,
    MPLC_OP_BNOT_I64 = 117,

    /* Shift / rotate: u8 bit-width operand (8/16/32/64) */
    MPLC_OP_SHL = 120,
    MPLC_OP_SHR = 121, /* logical shift right within width */
    MPLC_OP_ROL = 122,
    MPLC_OP_ROR = 123,

    /* Native standard-function call: u16 fn_id, u8 argc */
    MPLC_OP_NATIVE = 130,

    MPLC_OP_DEBUG_TRAP = 255
} mplc_opcode_t;

/* Native standard-function IDs (MPLC_OP_NATIVE).
 * Argument and result classes are fixed per function. */
typedef enum {
    /* Math on r64 */
    MPLC_FN_ABS_R64 = 0,
    MPLC_FN_SQRT    = 1,
    MPLC_FN_LN      = 2,
    MPLC_FN_LOG     = 3,
    MPLC_FN_EXP     = 4,
    MPLC_FN_SIN     = 5,
    MPLC_FN_COS     = 6,
    MPLC_FN_TAN     = 7,
    MPLC_FN_ASIN    = 8,
    MPLC_FN_ACOS    = 9,
    MPLC_FN_ATAN    = 10,
    MPLC_FN_ATAN2   = 11,
    MPLC_FN_EXPT    = 12, /* base ** exponent, r64 */

    /* Integer helpers */
    MPLC_FN_ABS_I32 = 20,
    MPLC_FN_ABS_I64 = 21,
    MPLC_FN_MIN_I32 = 22,
    MPLC_FN_MAX_I32 = 23,
    MPLC_FN_MIN_I64 = 24,
    MPLC_FN_MAX_I64 = 25,
    MPLC_FN_MIN_R64 = 26,
    MPLC_FN_MAX_R64 = 27,
    MPLC_FN_MIN_U32 = 28,
    MPLC_FN_MAX_U32 = 29,
    MPLC_FN_MIN_U64 = 30,
    MPLC_FN_MAX_U64 = 31,
    MPLC_FN_LIMIT_I32 = 32, /* (mn, in, mx) */
    MPLC_FN_LIMIT_I64 = 33,
    MPLC_FN_LIMIT_R64 = 34,
    MPLC_FN_LIMIT_U32 = 35,
    MPLC_FN_LIMIT_U64 = 36,
    MPLC_FN_TRUNC_I32 = 37, /* r64 -> i32, truncate toward zero */
    MPLC_FN_TRUNC_I64 = 38, /* r64 -> i64, truncate toward zero */

    /* String functions. String args are passed as i32 data-segment
     * addresses of [u8 len][bytes] buffers; capacity follows address
     * where noted. Destination is (addr, cap) pushed first. */
    MPLC_FN_STR_LEN     = 50, /* (str) -> i32 */
    MPLC_FN_STR_COPY    = 51, /* (dst, cap, src) -> dst */
    MPLC_FN_STR_CONCAT2 = 52, /* (dst, cap, a, b) -> dst */
    MPLC_FN_STR_LEFT    = 53, /* (dst, cap, src, n) -> dst */
    MPLC_FN_STR_RIGHT   = 54, /* (dst, cap, src, n) -> dst */
    MPLC_FN_STR_MID     = 55, /* (dst, cap, src, len, pos) -> dst */
    MPLC_FN_STR_INSERT  = 56, /* (dst, cap, a, b, pos) -> dst */
    MPLC_FN_STR_DELETE  = 57, /* (dst, cap, src, len, pos) -> dst */
    MPLC_FN_STR_REPLACE = 58, /* (dst, cap, a, b, len, pos) -> dst */
    MPLC_FN_STR_FIND    = 59, /* (a, b) -> i32 position or 0 */
    MPLC_FN_STR_CMP     = 60, /* (a, b) -> i32 (-1/0/1) */
    MPLC_FN_STR_FROM_LIT = 61, /* unused placeholder */
    MPLC_FN_MEM_COPY    = 62  /* (dst, src, size) -> dst; raw data copy */
} mplc_native_fn_t;

typedef enum {
    MPLC_FB_TON   = 0,
    MPLC_FB_TOF   = 1,
    MPLC_FB_TP    = 2,
    MPLC_FB_CTU   = 3,
    MPLC_FB_CTD   = 4,
    MPLC_FB_CTUD  = 5,
    MPLC_FB_R_TRIG = 6,
    MPLC_FB_F_TRIG = 7,
    MPLC_FB_SR    = 8,
    MPLC_FB_RS    = 9,

    /* PLCopen-inspired motion function blocks */
    MPLC_FB_MC_POWER                = 10,
    MPLC_FB_MC_RESET                = 11,
    MPLC_FB_MC_HOME                 = 12,
    MPLC_FB_MC_MOVE_ABSOLUTE        = 13,
    MPLC_FB_MC_MOVE_RELATIVE        = 14,
    MPLC_FB_MC_MOVE_VELOCITY        = 15,
    MPLC_FB_MC_STOP                 = 16,
    MPLC_FB_MC_HALT                 = 17,
    MPLC_FB_MC_READ_ACTUAL_POSITION = 18,
    MPLC_FB_MC_READ_STATUS          = 19,

    MPLC_FB_CUSTOM = 255
} mplc_native_fb_t;

typedef struct {
    uint32_t magic;
    uint16_t abi_version;
    uint16_t flags;
    uint32_t section_count;
    uint32_t default_cycle_us;
    uint32_t data_size;
    uint32_t fb_arena_size;
    uint32_t max_stack_depth;
    uint32_t reserved;
} mplc_pkg_header_t;

typedef struct {
    uint32_t type;
    uint32_t offset;
    uint32_t size;
} mplc_section_header_t;

typedef struct {
    uint16_t pou_id;
    uint8_t  kind;
    uint8_t  flags;
    uint32_t code_offset;
    uint32_t code_size;
    uint32_t data_offset;
    uint32_t data_size;
    uint32_t name_offset;
} mplc_pou_desc_t;

typedef struct {
    uint32_t period_us;
    uint32_t priority;
    uint16_t program_id;
    uint8_t  watchdog_factor;
    uint8_t  reserved;
} mplc_task_desc_t;

typedef struct {
    uint16_t index;
    uint8_t  type;
    uint8_t  direction;
    uint32_t data_offset;
    uint32_t name_offset;
} mplc_io_entry_t;

typedef struct {
    uint16_t fb_type;
    uint16_t instance_id;
    uint32_t instance_offset;
    uint32_t instance_size;
} mplc_fb_instance_t;

typedef struct {
    uint32_t offset;
    uint8_t  type;
    uint8_t  pou_id;
    uint16_t flags;
    uint32_t name_offset;
} mplc_symbol_t;

typedef struct {
    uint16_t step_id;
    uint16_t action_pou_id;
    uint32_t transition_offset;
    uint32_t action_offset;
    uint8_t  qualifier;
    uint8_t  reserved[3];
} mplc_sfc_step_t;

/* RETAIN section entry: a data-segment byte range persisted across restarts. */
typedef struct {
    uint32_t data_offset;
    uint32_t size;
} mplc_retain_range_t;

#ifdef __cplusplus
}
#endif

#endif /* MPLC_ABI_H */
