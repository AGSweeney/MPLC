/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_IR_H
#define MPLC_IR_H

#include "mplc_abi.h"
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    IR_EXPR_LITERAL,
    IR_EXPR_VAR,            /* absolute data-segment variable */
    IR_EXPR_IO,
    IR_EXPR_BINOP,
    IR_EXPR_UNOP,
    IR_EXPR_CALL,           /* user FUNCTION / FUNCTION_BLOCK invocation */
    IR_EXPR_CALL_NATIVE_FB,
    IR_EXPR_FB_OUTPUT,      /* bool output of native FB (legacy LD path) */
    IR_EXPR_FB_FIELD,       /* typed field of native FB instance */
    IR_EXPR_INST_VAR,       /* instance-relative member (inside FB body) */
    IR_EXPR_LOAD_IND,       /* indirect load; left = address expr (i32) */
    IR_EXPR_BIT,            /* single bit of a byte (%MX addressing) */
    IR_EXPR_CONV,           /* semantic type conversion of left */
    IR_EXPR_NATIVE_FN,      /* native standard function call */
    IR_EXPR_SELECT,         /* cond ? a : b (SEL/MUX lowering) */
    IR_EXPR_INST_BASE       /* current instance base address (i32) */
} ir_expr_kind_t;

typedef enum {
    IR_BIN_ADD, IR_BIN_SUB, IR_BIN_MUL, IR_BIN_DIV, IR_BIN_MOD,
    IR_BIN_AND, IR_BIN_OR, IR_BIN_XOR,
    IR_BIN_EQ, IR_BIN_NE, IR_BIN_LT, IR_BIN_LE, IR_BIN_GT, IR_BIN_GE,
    IR_BIN_SHL, IR_BIN_SHR, IR_BIN_ROL, IR_BIN_ROR
} ir_binop_t;

typedef enum {
    IR_UN_NOT, IR_UN_NEG
} ir_unop_t;

/* Where something came from. line: 1-based line of the input file, 0 = unknown.
 * element: persistent localId of a ladder element, 0 = none. */
typedef struct {
    uint32_t line;
    int32_t  element;
} ir_loc_t;

typedef struct ir_expr ir_expr_t;
typedef struct ir_stmt ir_stmt_t;

struct ir_expr {
    ir_expr_kind_t kind;
    ir_loc_t       loc;
    mplc_type_t    type;
    uint32_t       str_cap;   /* capacity for STRING-typed values */
    ir_expr_t     *left;
    ir_expr_t     *right;
    union {
        bool     lit_bool;
        int32_t  lit_i32;
        int64_t  lit_i64;
        double   lit_r64;
        uint32_t var_offset;  /* IR_EXPR_VAR / IR_EXPR_INST_VAR */
        uint16_t io_index;
        ir_binop_t binop;
        ir_unop_t  unop;
        struct {
            uint32_t offset;
            uint8_t  bit;
        } bit;
        struct {
            uint16_t   pou_id;
            bool       is_fb;       /* true: CALL_FB with instance address */
            ir_expr_t *inst_addr;   /* i32 address expr for FB calls */
            ir_stmt_t *arg_stores;  /* copy-in assignments, run before call */
            uint32_t   arg_store_count;
            ir_stmt_t *out_stores;  /* copy-out assignments, run after call */
            uint32_t   out_store_count;
            ir_expr_t *result;      /* value expr evaluated after call (or NULL) */
        } call;
        struct {
            mplc_native_fb_t fb_type;
            int32_t          instance_offset;
            int32_t          param_count;
            ir_expr_t      **params;
        } native_fb;
        struct {
            mplc_native_fb_t fb_type;
            int32_t          instance_offset;
            uint8_t          output_index;
        } fb_output;
        struct {
            mplc_native_fb_t fb_type;
            int32_t          instance_offset;
            uint8_t          field;      /* MPLC_FB_FIELD_* */
        } fb_field;
        struct {
            uint8_t src_type;
            uint8_t dst_type;
        } conv;
        struct {
            uint16_t    fn_id;
            uint8_t     argc;
            ir_expr_t **args;
        } native_fn;
        struct {
            ir_expr_t *cond;   /* left = a (false), right = b (true)? no: */
            ir_expr_t *a;      /* value when cond FALSE (SEL semantics)   */
            ir_expr_t *b;      /* value when cond TRUE                    */
        } select;
    } u;
};

typedef enum {
    IR_STMT_ASSIGN,
    IR_STMT_IF,
    IR_STMT_WHILE,
    IR_STMT_REPEAT,
    IR_STMT_FOR,
    IR_STMT_CASE,
    IR_STMT_EXIT,
    IR_STMT_CONTINUE,
    IR_STMT_RETURN,
    IR_STMT_EXPR,
    IR_STMT_LABEL,   /* jump target (LD network labels) */
    IR_STMT_GOTO     /* jump to label, optionally conditional */
} ir_stmt_kind_t;

typedef struct {
    ir_expr_t *cond;
    ir_stmt_t *then_stmts;
    uint32_t   then_count;
    ir_stmt_t *else_stmts;
    uint32_t   else_count;
} ir_if_t;

typedef struct {
    ir_expr_t *cond;
    ir_stmt_t *body;
    uint32_t   body_count;
} ir_while_t;

typedef struct {
    ir_stmt_t *body;
    uint32_t   body_count;
    ir_expr_t *until_cond;
} ir_repeat_t;

typedef struct {
    ir_expr_t *var;       /* control variable (assignable) */
    ir_expr_t *init;
    ir_expr_t *end;       /* should be side-effect free (temp) */
    ir_expr_t *by;        /* should be side-effect free (temp) */
    int8_t     by_sign;   /* 1 = positive, -1 = negative, 0 = runtime */
    ir_stmt_t *body;
    uint32_t   body_count;
} ir_for_t;

typedef struct {
    int64_t lo;
    int64_t hi;
} ir_case_label_t;

typedef struct {
    ir_case_label_t *labels;
    uint32_t         label_count;
    ir_stmt_t       *body;
    uint32_t         body_count;
} ir_case_branch_t;

typedef struct {
    ir_expr_t        *selector;   /* side-effect free (temp) */
    ir_case_branch_t *branches;
    uint32_t          branch_count;
    ir_stmt_t        *else_stmts;
    uint32_t          else_count;
} ir_case_t;

struct ir_stmt {
    ir_stmt_kind_t kind;
    ir_loc_t       loc;   /* zero = same as the enclosing statement */
    union {
        struct {
            ir_expr_t *target;
            ir_expr_t *value;
        } assign;
        ir_if_t     if_stmt;
        ir_while_t  while_stmt;
        ir_repeat_t repeat_stmt;
        ir_for_t    for_stmt;
        ir_case_t   case_stmt;
        ir_expr_t  *expr;
        struct {
            uint16_t   label_id;
            ir_expr_t *cond; /* NULL = unconditional */
        } jump;
    } u;
};

typedef enum {
    IR_POU_PROGRAM,
    IR_POU_FUNCTION,
    IR_POU_FUNCTION_BLOCK
} ir_pou_kind_t;

typedef struct {
    char          name[64];
    ir_pou_kind_t kind;
    uint16_t      pou_id;
    uint8_t       flags;        /* MPLC_POU_FLAG_* */
    ir_stmt_t    *stmts;
    uint32_t      stmt_count;
    mplc_type_t   return_type;
    uint32_t      instance_size; /* FUNCTION_BLOCK instance layout size */
} ir_pou_t;

typedef struct {
    char       name[64];
    uint32_t   offset;
    mplc_type_t type;
    mplc_io_direction_t direction;
    uint16_t   io_index;
} ir_var_t;

typedef struct {
    mplc_native_fb_t fb_type;
    int32_t          instance_offset;
    uint16_t         instance_id;
} ir_fb_instance_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
} ir_retain_range_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
    uint8_t *bytes; /* owned */
} ir_init_data_t;

/* Names for the compiler manifest; never used for code generation. */
typedef enum {
    IR_SYM_DATA,        /* absolute offset in the data segment */
    IR_SYM_INSTANCE,    /* offset inside a FUNCTION_BLOCK instance */
    IR_SYM_NATIVE_FB    /* offset in the native FB arena */
} ir_sym_storage_t;

typedef struct {
    char        scope[64];      /* POU name; empty = global */
    char        name[192];      /* members of FB instances: "Instance.Member" */
    char        type_name[64];
    ir_sym_storage_t storage;
    bool        scalar;         /* elementary and not STRING */
    mplc_type_t type;           /* only if scalar */
    uint32_t    offset;
    uint32_t    size;
    int         bit;            /* -1, or the bit of a %MX variable */
    mplc_io_direction_t direction;
    uint16_t    channel;        /* emitted channel if direction is not MEM */
    uint32_t    line;
} ir_symbol_t;

typedef struct {
    uint16_t pou_id;
    ir_loc_t loc;
    uint32_t rung;              /* 1-based */
    char     kind[16];
    char     name[64];
} ir_element_t;

typedef struct {
    ir_pou_t  *pous;
    uint32_t   pou_count;
    ir_var_t  *globals;
    uint32_t   global_count;
    ir_fb_instance_t *fb_instances;
    uint32_t   fb_instance_count;
    uint32_t   fb_arena_size;
    uint32_t   default_cycle_us;
    ir_retain_range_t *retain_ranges;
    uint32_t   retain_range_count;
    ir_init_data_t *init_data;
    uint32_t   init_data_count;
    ir_symbol_t  *symbols;
    uint32_t   symbol_count;
    ir_element_t *elements;
    uint32_t   element_count;
} ir_module_t;

ir_expr_t *ir_expr_literal_bool(bool v);
ir_expr_t *ir_expr_literal_i32(int32_t v);
ir_expr_t *ir_expr_literal_typed_i32(int32_t v, mplc_type_t type);
ir_expr_t *ir_expr_literal_i64(int64_t v, mplc_type_t type);
ir_expr_t *ir_expr_literal_r64(double v, mplc_type_t type);
ir_expr_t *ir_expr_literal_str(uint32_t data_offset, uint32_t cap);
ir_expr_t *ir_expr_var(uint32_t offset, mplc_type_t type);
ir_expr_t *ir_expr_inst_var(uint32_t offset, mplc_type_t type);
ir_expr_t *ir_expr_io(uint16_t index, mplc_type_t type);
ir_expr_t *ir_expr_bit(uint32_t offset, uint8_t bit);
ir_expr_t *ir_expr_binop(ir_binop_t op, ir_expr_t *l, ir_expr_t *r, mplc_type_t type);
ir_expr_t *ir_expr_unop(ir_unop_t op, ir_expr_t *e, mplc_type_t type);
ir_expr_t *ir_expr_conv(ir_expr_t *e, mplc_type_t src, mplc_type_t dst);
ir_expr_t *ir_expr_load_ind(ir_expr_t *addr, mplc_type_t type);
ir_expr_t *ir_expr_native_fn(uint16_t fn_id, ir_expr_t **args, int argc, mplc_type_t type);
ir_expr_t *ir_expr_inst_base(void);
ir_expr_t *ir_expr_select(ir_expr_t *cond, ir_expr_t *a, ir_expr_t *b, mplc_type_t type);
ir_expr_t *ir_expr_call_native_fb(mplc_native_fb_t fb, int32_t inst_off, ir_expr_t **params, int n);
ir_expr_t *ir_expr_fb_output(mplc_native_fb_t fb, int32_t inst_off, uint8_t output_index);
ir_expr_t *ir_expr_fb_field(mplc_native_fb_t fb, int32_t inst_off, uint8_t field,
                            mplc_type_t type);
ir_expr_t *ir_expr_call(uint16_t pou_id, bool is_fb, ir_expr_t *inst_addr,
                        ir_stmt_t *arg_stores, uint32_t arg_store_count,
                        ir_stmt_t *out_stores, uint32_t out_store_count,
                        ir_expr_t *result, mplc_type_t type);

/* Location stamped on every expression created from now on. The compiler is
 * single-threaded. */
void     ir_set_loc(uint32_t line, int32_t element);
ir_loc_t ir_get_loc(void);

void ir_module_init(ir_module_t *mod);
void ir_module_free(ir_module_t *mod);
int  ir_module_add_pou(ir_module_t *mod, const ir_pou_t *pou);
int  ir_module_add_global(ir_module_t *mod, const ir_var_t *var);
int  ir_module_add_fb_instance(ir_module_t *mod, mplc_native_fb_t fb_type,
                               int32_t instance_offset, uint16_t instance_id);
int  ir_module_add_retain_range(ir_module_t *mod, uint32_t offset, uint32_t size);
int  ir_module_add_symbol(ir_module_t *mod, const ir_symbol_t *symbol);
int  ir_module_add_element(ir_module_t *mod, const ir_element_t *element);
int  ir_module_add_init_data(ir_module_t *mod, uint32_t offset,
                             const uint8_t *bytes, uint32_t size);

#endif
