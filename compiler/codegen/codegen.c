/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "codegen.h"
#include <stdlib.h>
#include <string.h>

void codegen_buf_init(codegen_buf_t *buf)
{
    memset(buf, 0, sizeof(*buf));
}

void codegen_buf_free(codegen_buf_t *buf)
{
    free(buf->bytes);
    free(buf->marks);
    memset(buf, 0, sizeof(*buf));
}

static int ensure_cap(codegen_buf_t *buf, uint32_t need)
{
    if (buf->size + need <= buf->capacity) {
        return 0;
    }
    uint32_t cap = buf->capacity ? buf->capacity * 2U : 256U;
    while (cap < buf->size + need) {
        cap *= 2U;
    }
    uint8_t *nb = (uint8_t *)realloc(buf->bytes, cap);
    if (!nb) return -1;
    buf->bytes = nb;
    buf->capacity = cap;
    return 0;
}

void codegen_emit_u8(codegen_buf_t *buf, uint8_t v)
{
    if (ensure_cap(buf, 1U) != 0) return;
    buf->bytes[buf->size++] = v;
}

void codegen_emit_u16(codegen_buf_t *buf, uint16_t v)
{
    codegen_emit_u8(buf, (uint8_t)(v & 0xFFU));
    codegen_emit_u8(buf, (uint8_t)((v >> 8) & 0xFFU));
}

void codegen_emit_u32(codegen_buf_t *buf, uint32_t v)
{
    codegen_emit_u8(buf, (uint8_t)(v & 0xFFU));
    codegen_emit_u8(buf, (uint8_t)((v >> 8) & 0xFFU));
    codegen_emit_u8(buf, (uint8_t)((v >> 16) & 0xFFU));
    codegen_emit_u8(buf, (uint8_t)((v >> 24) & 0xFFU));
}

void codegen_emit_i32(codegen_buf_t *buf, int32_t v)
{
    codegen_emit_u32(buf, (uint32_t)v);
}

void codegen_emit_u64(codegen_buf_t *buf, uint64_t v)
{
    codegen_emit_u32(buf, (uint32_t)(v & 0xFFFFFFFFU));
    codegen_emit_u32(buf, (uint32_t)(v >> 32));
}

static void patch_u32(codegen_buf_t *buf, uint32_t pos, uint32_t v)
{
    if (pos + 4U > buf->size) return;
    buf->bytes[pos]      = (uint8_t)(v & 0xFFU);
    buf->bytes[pos + 1U] = (uint8_t)((v >> 8) & 0xFFU);
    buf->bytes[pos + 2U] = (uint8_t)((v >> 16) & 0xFFU);
    buf->bytes[pos + 3U] = (uint8_t)((v >> 24) & 0xFFU);
}

static void track_push(codegen_buf_t *buf)
{
    buf->stack_depth++;
    if (buf->stack_depth > buf->max_stack) {
        buf->max_stack = buf->stack_depth;
    }
}

static void track_pop(codegen_buf_t *buf, uint32_t n)
{
    if (buf->stack_depth >= n) {
        buf->stack_depth -= n;
    } else {
        buf->stack_depth = 0;
    }
}

/* ---- source locations: never influence the emitted bytes ---- */

static ir_loc_t set_loc(codegen_buf_t *buf, ir_loc_t loc)
{
    ir_loc_t before = buf->loc;
    if (loc.line == before.line && loc.element == before.element) {
        return before;
    }
    buf->loc = loc;
    if (buf->mark_count > 0U && buf->marks[buf->mark_count - 1U].offset == buf->size) {
        buf->marks[buf->mark_count - 1U].loc = loc;
        return before;
    }
    if (buf->mark_count == buf->mark_capacity) {
        uint32_t cap = buf->mark_capacity ? buf->mark_capacity * 2U : 64U;
        codegen_mark_t *m = (codegen_mark_t *)realloc(buf->marks, cap * sizeof(*m));
        if (!m) return before;
        buf->marks = m;
        buf->mark_capacity = cap;
    }
    buf->marks[buf->mark_count].offset = buf->size;
    buf->marks[buf->mark_count].loc = loc;
    buf->mark_count++;
    return before;
}

/* ---- loop context for EXIT / CONTINUE ---- */

#define CG_MAX_LOOP_DEPTH   16U
#define CG_MAX_LOOP_PATCHES 64U

typedef struct {
    uint32_t exit_patches[CG_MAX_LOOP_PATCHES];
    uint32_t exit_count;
    uint32_t continue_patches[CG_MAX_LOOP_PATCHES];
    uint32_t continue_count;
} cg_loop_t;

#define CG_MAX_LABELS 128U

typedef struct {
    codegen_buf_t *buf;
    cg_loop_t      loops[CG_MAX_LOOP_DEPTH];
    uint32_t       loop_depth;
    uint32_t       label_pos[CG_MAX_LABELS];
    bool           label_set[CG_MAX_LABELS];
    struct {
        uint32_t patch_pos;
        uint16_t label_id;
    }              gotos[CG_MAX_LABELS];
    uint32_t       goto_count;
} cg_ctx_t;

static cg_loop_t *cg_loop_push(cg_ctx_t *ctx)
{
    if (ctx->loop_depth >= CG_MAX_LOOP_DEPTH) {
        return NULL;
    }
    memset(&ctx->loops[ctx->loop_depth], 0, sizeof(cg_loop_t));
    return &ctx->loops[ctx->loop_depth++];
}

static void cg_loop_pop(cg_ctx_t *ctx, uint32_t exit_target, uint32_t continue_target)
{
    uint32_t i;
    if (ctx->loop_depth == 0U) {
        return;
    }
    cg_loop_t *loop = &ctx->loops[--ctx->loop_depth];
    for (i = 0; i < loop->exit_count; i++) {
        patch_u32(ctx->buf, loop->exit_patches[i], exit_target);
    }
    for (i = 0; i < loop->continue_count; i++) {
        patch_u32(ctx->buf, loop->continue_patches[i], continue_target);
    }
}

/* ---- expression helpers ---- */

static bool expr_pushes(const ir_expr_t *e)
{
    if (!e) return false;
    if (e->kind == IR_EXPR_CALL_NATIVE_FB) return false;
    if (e->kind == IR_EXPR_CALL) return e->u.call.result != NULL;
    return true;
}

static void gen_expr(cg_ctx_t *ctx, const ir_expr_t *e);
static void gen_expr_body(cg_ctx_t *ctx, const ir_expr_t *e);
static void gen_stmt(cg_ctx_t *ctx, const ir_stmt_t *s);
static void gen_stmt_body(cg_ctx_t *ctx, const ir_stmt_t *s);

static void gen_binop(cg_ctx_t *ctx, const ir_expr_t *e)
{
    codegen_buf_t *buf = ctx->buf;
    mplc_type_t opnd_type = e->left ? e->left->type : e->type;
    mplc_class_t cls;
    bool sign;

    gen_expr(ctx, e->left);
    gen_expr(ctx, e->right);

    switch (e->u.binop) {
    case IR_BIN_EQ: case IR_BIN_NE: case IR_BIN_LT:
    case IR_BIN_LE: case IR_BIN_GT: case IR_BIN_GE:
        cls = mplc_type_class(opnd_type);
        break;
    default:
        cls = mplc_type_class(e->type);
        opnd_type = e->type;
        break;
    }
    sign = mplc_type_is_signed(opnd_type);

    switch (e->u.binop) {
    case IR_BIN_ADD:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_ADD_R64
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_ADD_I64
                                                     : MPLC_OP_ADD_I32);
        break;
    case IR_BIN_SUB:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_SUB_R64
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_SUB_I64
                                                     : MPLC_OP_SUB_I32);
        break;
    case IR_BIN_MUL:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_MUL_R64
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_MUL_I64
                                                     : MPLC_OP_MUL_I32);
        break;
    case IR_BIN_DIV:
        if (cls == MPLC_CLASS_R64) {
            codegen_emit_u8(buf, MPLC_OP_DIV_R64);
        } else if (cls == MPLC_CLASS_I64) {
            codegen_emit_u8(buf, sign ? MPLC_OP_DIV_I64 : MPLC_OP_DIV_U64);
        } else {
            codegen_emit_u8(buf, sign ? MPLC_OP_DIV_I32 : MPLC_OP_DIV_U32);
        }
        break;
    case IR_BIN_MOD:
        if (cls == MPLC_CLASS_I64) {
            codegen_emit_u8(buf, sign ? MPLC_OP_MOD_I64 : MPLC_OP_MOD_U64);
        } else {
            codegen_emit_u8(buf, sign ? MPLC_OP_MOD_I32 : MPLC_OP_MOD_U32);
        }
        break;
    case IR_BIN_AND:
        codegen_emit_u8(buf, cls == MPLC_CLASS_BOOL ? MPLC_OP_AND
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_BAND_I64
                                                     : MPLC_OP_BAND_I32);
        break;
    case IR_BIN_OR:
        codegen_emit_u8(buf, cls == MPLC_CLASS_BOOL ? MPLC_OP_OR
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_BOR_I64
                                                     : MPLC_OP_BOR_I32);
        break;
    case IR_BIN_XOR:
        codegen_emit_u8(buf, cls == MPLC_CLASS_BOOL ? MPLC_OP_XOR
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_BXOR_I64
                                                     : MPLC_OP_BXOR_I32);
        break;
    case IR_BIN_EQ:
        codegen_emit_u8(buf, cls == MPLC_CLASS_BOOL ? MPLC_OP_EQ_BOOL
                             : cls == MPLC_CLASS_R64 ? MPLC_OP_EQ_R64
                             : cls == MPLC_CLASS_I64 ? MPLC_OP_EQ_I64
                                                     : MPLC_OP_EQ_I32);
        break;
    case IR_BIN_NE:
        if (cls == MPLC_CLASS_BOOL) {
            codegen_emit_u8(buf, MPLC_OP_EQ_BOOL);
            codegen_emit_u8(buf, MPLC_OP_NOT);
        } else {
            codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_NE_R64
                                 : cls == MPLC_CLASS_I64 ? MPLC_OP_NE_I64
                                                         : MPLC_OP_NE_I32);
        }
        break;
    case IR_BIN_LT:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_LT_R64
                             : cls == MPLC_CLASS_I64 ? (sign ? MPLC_OP_LT_I64 : MPLC_OP_LT_U64)
                                                     : (sign ? MPLC_OP_LT_I32 : MPLC_OP_LT_U32));
        break;
    case IR_BIN_LE:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_LE_R64
                             : cls == MPLC_CLASS_I64 ? (sign ? MPLC_OP_LE_I64 : MPLC_OP_LE_U64)
                                                     : (sign ? MPLC_OP_LE_I32 : MPLC_OP_LE_U32));
        break;
    case IR_BIN_GT:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_GT_R64
                             : cls == MPLC_CLASS_I64 ? (sign ? MPLC_OP_GT_I64 : MPLC_OP_GT_U64)
                                                     : (sign ? MPLC_OP_GT_I32 : MPLC_OP_GT_U32));
        break;
    case IR_BIN_GE:
        codegen_emit_u8(buf, cls == MPLC_CLASS_R64 ? MPLC_OP_GE_R64
                             : cls == MPLC_CLASS_I64 ? (sign ? MPLC_OP_GE_I64 : MPLC_OP_GE_U64)
                                                     : (sign ? MPLC_OP_GE_I32 : MPLC_OP_GE_U32));
        break;
    case IR_BIN_SHL:
    case IR_BIN_SHR:
    case IR_BIN_ROL:
    case IR_BIN_ROR: {
        uint8_t op = e->u.binop == IR_BIN_SHL ? MPLC_OP_SHL
                     : e->u.binop == IR_BIN_SHR ? MPLC_OP_SHR
                     : e->u.binop == IR_BIN_ROL ? MPLC_OP_ROL
                                                : MPLC_OP_ROR;
        codegen_emit_u8(buf, op);
        codegen_emit_u8(buf, (uint8_t)mplc_type_bits(e->type));
        break;
    }
    default:
        break;
    }
    track_pop(buf, 1U);
}

static void gen_expr(cg_ctx_t *ctx, const ir_expr_t *e)
{
    ir_loc_t before;
    if (!e) return;
    before = set_loc(ctx->buf, e->loc.line ? e->loc : ctx->buf->loc);
    gen_expr_body(ctx, e);
    set_loc(ctx->buf, before);
}

static void gen_expr_body(cg_ctx_t *ctx, const ir_expr_t *e)
{
    codegen_buf_t *buf = ctx->buf;
    if (!e) return;

    switch (e->kind) {
    case IR_EXPR_LITERAL:
        switch (mplc_type_class(e->type)) {
        case MPLC_CLASS_BOOL:
            codegen_emit_u8(buf, MPLC_OP_PUSH_BOOL);
            codegen_emit_u8(buf, e->u.lit_bool ? 1U : 0U);
            break;
        case MPLC_CLASS_I64:
            codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
            codegen_emit_u64(buf, (uint64_t)e->u.lit_i64);
            break;
        case MPLC_CLASS_R64: {
            union { double d; uint64_t u; } cvt;
            cvt.d = e->u.lit_r64;
            codegen_emit_u8(buf, MPLC_OP_PUSH_R64);
            codegen_emit_u64(buf, cvt.u);
            break;
        }
        case MPLC_CLASS_STR:
            codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
            codegen_emit_i32(buf, (int32_t)e->u.var_offset);
            break;
        default:
            codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
            codegen_emit_i32(buf, e->u.lit_i32);
            break;
        }
        track_push(buf);
        break;

    case IR_EXPR_VAR:
        codegen_emit_u8(buf, MPLC_OP_LOAD_VAR);
        codegen_emit_u8(buf, (uint8_t)e->type);
        codegen_emit_u32(buf, e->u.var_offset);
        track_push(buf);
        break;

    case IR_EXPR_INST_VAR:
        codegen_emit_u8(buf, MPLC_OP_LOAD_INST);
        codegen_emit_u8(buf, (uint8_t)e->type);
        codegen_emit_u32(buf, e->u.var_offset);
        track_push(buf);
        break;

    case IR_EXPR_IO:
        codegen_emit_u8(buf, MPLC_OP_LOAD_IO);
        codegen_emit_u16(buf, e->u.io_index);
        track_push(buf);
        break;

    case IR_EXPR_BIT:
        codegen_emit_u8(buf, MPLC_OP_LOAD_BIT);
        codegen_emit_u32(buf, e->u.bit.offset);
        codegen_emit_u8(buf, e->u.bit.bit);
        track_push(buf);
        break;

    case IR_EXPR_INST_BASE:
        codegen_emit_u8(buf, MPLC_OP_PUSH_BASE);
        track_push(buf);
        break;

    case IR_EXPR_LOAD_IND:
        gen_expr(ctx, e->left);
        codegen_emit_u8(buf, MPLC_OP_LOAD_IND);
        codegen_emit_u8(buf, (uint8_t)e->type);
        break;

    case IR_EXPR_BINOP:
        gen_binop(ctx, e);
        break;

    case IR_EXPR_UNOP:
        gen_expr(ctx, e->left);
        if (e->u.unop == IR_UN_NOT) {
            switch (mplc_type_class(e->type)) {
            case MPLC_CLASS_BOOL:
                codegen_emit_u8(buf, MPLC_OP_NOT);
                break;
            case MPLC_CLASS_I64:
                codegen_emit_u8(buf, MPLC_OP_BNOT_I64);
                break;
            default:
                codegen_emit_u8(buf, MPLC_OP_BNOT_I32);
                /* Mask back to declared width for narrow bit strings. */
                if (mplc_type_bits(e->type) < 32U) {
                    codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                    codegen_emit_i32(buf, (int32_t)((1U << mplc_type_bits(e->type)) - 1U));
                    track_push(buf);
                    codegen_emit_u8(buf, MPLC_OP_BAND_I32);
                    track_pop(buf, 1U);
                }
                break;
            }
        } else if (e->u.unop == IR_UN_NEG) {
            switch (mplc_type_class(e->type)) {
            case MPLC_CLASS_R64:
                codegen_emit_u8(buf, MPLC_OP_NEG_R64);
                break;
            case MPLC_CLASS_I64:
                codegen_emit_u8(buf, MPLC_OP_NEG_I64);
                break;
            default:
                codegen_emit_u8(buf, MPLC_OP_NEG_I32);
                break;
            }
        }
        break;

    case IR_EXPR_CONV:
        gen_expr(ctx, e->left);
        codegen_emit_u8(buf, MPLC_OP_CONV);
        codegen_emit_u8(buf, e->u.conv.src_type);
        codegen_emit_u8(buf, e->u.conv.dst_type);
        break;

    case IR_EXPR_NATIVE_FN: {
        int i;
        for (i = 0; i < e->u.native_fn.argc; i++) {
            gen_expr(ctx, e->u.native_fn.args[i]);
        }
        codegen_emit_u8(buf, MPLC_OP_NATIVE);
        codegen_emit_u16(buf, e->u.native_fn.fn_id);
        codegen_emit_u8(buf, e->u.native_fn.argc);
        if (e->u.native_fn.argc > 0U) {
            track_pop(buf, (uint32_t)(e->u.native_fn.argc - 1U));
        } else {
            track_push(buf);
        }
        break;
    }

    case IR_EXPR_SELECT: {
        uint32_t to_b, to_end;
        gen_expr(ctx, e->u.select.cond);
        codegen_emit_u8(buf, MPLC_OP_JMP_IF);
        to_b = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U);
        gen_expr(ctx, e->u.select.a);
        codegen_emit_u8(buf, MPLC_OP_JMP);
        to_end = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U); /* only one branch value lives at runtime */
        patch_u32(buf, to_b, buf->size);
        gen_expr(ctx, e->u.select.b);
        patch_u32(buf, to_end, buf->size);
        break;
    }

    case IR_EXPR_CALL: {
        uint32_t i;
        for (i = 0; i < e->u.call.arg_store_count; i++) {
            gen_stmt(ctx, &e->u.call.arg_stores[i]);
        }
        if (e->u.call.is_fb) {
            gen_expr(ctx, e->u.call.inst_addr);
            codegen_emit_u8(buf, MPLC_OP_CALL_FB);
            codegen_emit_u16(buf, e->u.call.pou_id);
            track_pop(buf, 1U);
        } else {
            codegen_emit_u8(buf, MPLC_OP_CALL);
            codegen_emit_u16(buf, e->u.call.pou_id);
        }
        for (i = 0; i < e->u.call.out_store_count; i++) {
            gen_stmt(ctx, &e->u.call.out_stores[i]);
        }
        if (e->u.call.result) {
            gen_expr(ctx, e->u.call.result);
        }
        break;
    }

    case IR_EXPR_CALL_NATIVE_FB: {
        int i;
        for (i = 0; i < e->u.native_fb.param_count; i++) {
            gen_expr(ctx, e->u.native_fb.params[i]);
        }
        if (e->left) {
            /* Dynamic instance offset (native FB member of a user FB) */
            gen_expr(ctx, e->left);
            codegen_emit_u8(buf, MPLC_OP_CALL_NATIVE_FB_DYN);
            codegen_emit_u16(buf, (uint16_t)e->u.native_fb.fb_type);
            codegen_emit_i32(buf, e->u.native_fb.param_count);
            track_pop(buf, 1U);
        } else {
            codegen_emit_u8(buf, MPLC_OP_CALL_NATIVE_FB);
            codegen_emit_u16(buf, (uint16_t)e->u.native_fb.fb_type);
            codegen_emit_i32(buf, e->u.native_fb.instance_offset);
            codegen_emit_i32(buf, e->u.native_fb.param_count);
        }
        track_pop(buf, (uint32_t)e->u.native_fb.param_count);
        break;
    }

    case IR_EXPR_FB_OUTPUT:
        codegen_emit_u8(buf, MPLC_OP_READ_FB_BOOL);
        codegen_emit_u16(buf, (uint16_t)e->u.fb_output.fb_type);
        codegen_emit_i32(buf, e->u.fb_output.instance_offset);
        codegen_emit_u8(buf, e->u.fb_output.output_index);
        track_push(buf);
        break;

    case IR_EXPR_FB_FIELD:
        if (e->left) {
            gen_expr(ctx, e->left);
            codegen_emit_u8(buf, MPLC_OP_READ_FB_FIELD_DYN);
            codegen_emit_u16(buf, (uint16_t)e->u.fb_field.fb_type);
            codegen_emit_u8(buf, e->u.fb_field.field);
            codegen_emit_u8(buf, (uint8_t)e->type);
        } else {
            codegen_emit_u8(buf, MPLC_OP_READ_FB_FIELD);
            codegen_emit_u16(buf, (uint16_t)e->u.fb_field.fb_type);
            codegen_emit_i32(buf, e->u.fb_field.instance_offset);
            codegen_emit_u8(buf, e->u.fb_field.field);
            codegen_emit_u8(buf, (uint8_t)e->type);
            track_push(buf);
        }
        break;

    default:
        break;
    }
}

static void gen_store_to(cg_ctx_t *ctx, const ir_expr_t *target)
{
    codegen_buf_t *buf = ctx->buf;
    if (!target) {
        codegen_emit_u8(buf, MPLC_OP_DROP);
        track_pop(buf, 1U);
        return;
    }
    switch (target->kind) {
    case IR_EXPR_VAR:
        codegen_emit_u8(buf, MPLC_OP_STORE_VAR);
        codegen_emit_u8(buf, (uint8_t)target->type);
        codegen_emit_u32(buf, target->u.var_offset);
        break;
    case IR_EXPR_INST_VAR:
        codegen_emit_u8(buf, MPLC_OP_STORE_INST);
        codegen_emit_u8(buf, (uint8_t)target->type);
        codegen_emit_u32(buf, target->u.var_offset);
        break;
    case IR_EXPR_IO:
        codegen_emit_u8(buf, MPLC_OP_STORE_IO);
        codegen_emit_u16(buf, target->u.io_index);
        break;
    case IR_EXPR_BIT:
        codegen_emit_u8(buf, MPLC_OP_STORE_BIT);
        codegen_emit_u32(buf, target->u.bit.offset);
        codegen_emit_u8(buf, target->u.bit.bit);
        break;
    case IR_EXPR_LOAD_IND:
        gen_expr(ctx, target->left);
        codegen_emit_u8(buf, MPLC_OP_STORE_IND);
        codegen_emit_u8(buf, (uint8_t)target->type);
        track_pop(buf, 1U);
        break;
    default:
        codegen_emit_u8(buf, MPLC_OP_DROP);
        break;
    }
    track_pop(buf, 1U);
}

static void gen_stmt_list(cg_ctx_t *ctx, const ir_stmt_t *stmts, uint32_t count)
{
    uint32_t i;
    for (i = 0; i < count; i++) {
        gen_stmt(ctx, &stmts[i]);
    }
}

static void gen_stmt(cg_ctx_t *ctx, const ir_stmt_t *s)
{
    ir_loc_t before;
    if (!s) return;
    before = set_loc(ctx->buf, s->loc.line ? s->loc : ctx->buf->loc);
    gen_stmt_body(ctx, s);
    set_loc(ctx->buf, before);
}

static void gen_stmt_body(cg_ctx_t *ctx, const ir_stmt_t *s)
{
    codegen_buf_t *buf = ctx->buf;
    if (!s) return;
    switch (s->kind) {
    case IR_STMT_ASSIGN:
        gen_expr(ctx, s->u.assign.value);
        gen_store_to(ctx, s->u.assign.target);
        break;
    case IR_STMT_EXPR:
        gen_expr(ctx, s->u.expr);
        if (expr_pushes(s->u.expr)) {
            codegen_emit_u8(buf, MPLC_OP_DROP);
            track_pop(buf, 1U);
        }
        break;
    case IR_STMT_IF: {
        uint32_t jmp_pos;
        uint32_t end_jmp = 0U;
        gen_expr(ctx, s->u.if_stmt.cond);
        codegen_emit_u8(buf, MPLC_OP_JMP_IFNOT);
        jmp_pos = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U);
        gen_stmt_list(ctx, s->u.if_stmt.then_stmts, s->u.if_stmt.then_count);
        if (s->u.if_stmt.else_count > 0U) {
            codegen_emit_u8(buf, MPLC_OP_JMP);
            end_jmp = buf->size;
            codegen_emit_u32(buf, 0U);
            patch_u32(buf, jmp_pos, buf->size);
            gen_stmt_list(ctx, s->u.if_stmt.else_stmts, s->u.if_stmt.else_count);
            patch_u32(buf, end_jmp, buf->size);
        } else {
            patch_u32(buf, jmp_pos, buf->size);
        }
        break;
    }
    case IR_STMT_WHILE: {
        uint32_t loop_start = buf->size;
        uint32_t exit_jmp;
        cg_loop_t *loop = cg_loop_push(ctx);
        gen_expr(ctx, s->u.while_stmt.cond);
        codegen_emit_u8(buf, MPLC_OP_JMP_IFNOT);
        exit_jmp = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U);
        gen_stmt_list(ctx, s->u.while_stmt.body, s->u.while_stmt.body_count);
        codegen_emit_u8(buf, MPLC_OP_JMP);
        codegen_emit_u32(buf, loop_start);
        patch_u32(buf, exit_jmp, buf->size);
        if (loop) {
            cg_loop_pop(ctx, buf->size, loop_start);
        }
        break;
    }
    case IR_STMT_REPEAT: {
        const uint32_t loop_start = buf->size;
        uint32_t exit_pos;
        uint32_t cond_pos;
        cg_loop_t *loop = cg_loop_push(ctx);
        gen_stmt_list(ctx, s->u.repeat_stmt.body, s->u.repeat_stmt.body_count);
        cond_pos = buf->size;
        gen_expr(ctx, s->u.repeat_stmt.until_cond);
        codegen_emit_u8(buf, MPLC_OP_JMP_IF);
        exit_pos = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U);
        codegen_emit_u8(buf, MPLC_OP_JMP);
        codegen_emit_u32(buf, loop_start);
        patch_u32(buf, exit_pos, buf->size);
        if (loop) {
            cg_loop_pop(ctx, buf->size, cond_pos);
        }
        break;
    }
    case IR_STMT_FOR: {
        const ir_for_t *f = &s->u.for_stmt;
        uint32_t loop_start;
        uint32_t exit_jmp;
        uint32_t incr_pos;
        cg_loop_t *loop;
        ir_stmt_t init;

        memset(&init, 0, sizeof(init));
        init.kind = IR_STMT_ASSIGN;
        init.u.assign.target = f->var;
        init.u.assign.value = f->init;
        gen_stmt(ctx, &init);

        loop = cg_loop_push(ctx);
        loop_start = buf->size;

        /* Loop condition */
        {
            bool wide = mplc_type_class(f->var->type) == MPLC_CLASS_I64;
            if (f->by_sign > 0) {
                gen_expr(ctx, f->var);
                gen_expr(ctx, f->end);
                codegen_emit_u8(buf, wide ? MPLC_OP_LE_I64 : MPLC_OP_LE_I32);
                track_pop(buf, 1U);
            } else if (f->by_sign < 0) {
                gen_expr(ctx, f->var);
                gen_expr(ctx, f->end);
                codegen_emit_u8(buf, wide ? MPLC_OP_GE_I64 : MPLC_OP_GE_I32);
                track_pop(buf, 1U);
            } else {
                /* direction unknown until runtime:
                 * (by >= 0 AND var <= end) OR (by < 0 AND var >= end) */
                gen_expr(ctx, f->by);
                if (wide) {
                    codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
                    codegen_emit_u64(buf, 0U);
                } else {
                    codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                    codegen_emit_i32(buf, 0);
                }
                track_push(buf);
                codegen_emit_u8(buf, wide ? MPLC_OP_GE_I64 : MPLC_OP_GE_I32);
                track_pop(buf, 1U);
                gen_expr(ctx, f->var);
                gen_expr(ctx, f->end);
                codegen_emit_u8(buf, wide ? MPLC_OP_LE_I64 : MPLC_OP_LE_I32);
                track_pop(buf, 1U);
                codegen_emit_u8(buf, MPLC_OP_AND);
                track_pop(buf, 1U);
                gen_expr(ctx, f->by);
                if (wide) {
                    codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
                    codegen_emit_u64(buf, 0U);
                } else {
                    codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                    codegen_emit_i32(buf, 0);
                }
                track_push(buf);
                codegen_emit_u8(buf, wide ? MPLC_OP_LT_I64 : MPLC_OP_LT_I32);
                track_pop(buf, 1U);
                gen_expr(ctx, f->var);
                gen_expr(ctx, f->end);
                codegen_emit_u8(buf, wide ? MPLC_OP_GE_I64 : MPLC_OP_GE_I32);
                track_pop(buf, 1U);
                codegen_emit_u8(buf, MPLC_OP_AND);
                track_pop(buf, 1U);
                codegen_emit_u8(buf, MPLC_OP_OR);
                track_pop(buf, 1U);
            }
        }
        codegen_emit_u8(buf, MPLC_OP_JMP_IFNOT);
        exit_jmp = buf->size;
        codegen_emit_u32(buf, 0U);
        track_pop(buf, 1U);

        gen_stmt_list(ctx, f->body, f->body_count);

        /* Increment: var := var + by */
        incr_pos = buf->size;
        gen_expr(ctx, f->var);
        gen_expr(ctx, f->by);
        codegen_emit_u8(buf, mplc_type_class(f->var->type) == MPLC_CLASS_I64
                                 ? MPLC_OP_ADD_I64 : MPLC_OP_ADD_I32);
        track_pop(buf, 1U);
        gen_store_to(ctx, f->var);

        codegen_emit_u8(buf, MPLC_OP_JMP);
        codegen_emit_u32(buf, loop_start);
        patch_u32(buf, exit_jmp, buf->size);
        if (loop) {
            cg_loop_pop(ctx, buf->size, incr_pos);
        }
        break;
    }
    case IR_STMT_CASE: {
        const ir_case_t *c = &s->u.case_stmt;
        uint32_t end_jumps[64];
        uint32_t end_jump_count = 0U;
        uint32_t b, l;
        mplc_class_t cls = mplc_type_class(c->selector->type);

        for (b = 0; b < c->branch_count; b++) {
            const ir_case_branch_t *br = &c->branches[b];
            uint32_t match_jumps[64];
            uint32_t match_count = 0U;
            uint32_t skip_jmp;

            for (l = 0; l < br->label_count && l < 64U; l++) {
                const ir_case_label_t *lab = &br->labels[l];
                if (lab->lo == lab->hi) {
                    gen_expr(ctx, c->selector);
                    if (cls == MPLC_CLASS_I64) {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
                        codegen_emit_u64(buf, (uint64_t)lab->lo);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_EQ_I64);
                    } else {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                        codegen_emit_i32(buf, (int32_t)lab->lo);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_EQ_I32);
                    }
                    track_pop(buf, 1U);
                } else {
                    /* selector >= lo AND selector <= hi */
                    gen_expr(ctx, c->selector);
                    if (cls == MPLC_CLASS_I64) {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
                        codegen_emit_u64(buf, (uint64_t)lab->lo);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_GE_I64);
                    } else {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                        codegen_emit_i32(buf, (int32_t)lab->lo);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_GE_I32);
                    }
                    track_pop(buf, 1U);
                    gen_expr(ctx, c->selector);
                    if (cls == MPLC_CLASS_I64) {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I64);
                        codegen_emit_u64(buf, (uint64_t)lab->hi);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_LE_I64);
                    } else {
                        codegen_emit_u8(buf, MPLC_OP_PUSH_I32);
                        codegen_emit_i32(buf, (int32_t)lab->hi);
                        track_push(buf);
                        codegen_emit_u8(buf, MPLC_OP_LE_I32);
                    }
                    track_pop(buf, 1U);
                    codegen_emit_u8(buf, MPLC_OP_AND);
                    track_pop(buf, 1U);
                }
                codegen_emit_u8(buf, MPLC_OP_JMP_IF);
                if (match_count < 64U) {
                    match_jumps[match_count++] = buf->size;
                }
                codegen_emit_u32(buf, 0U);
                track_pop(buf, 1U);
            }

            codegen_emit_u8(buf, MPLC_OP_JMP);
            skip_jmp = buf->size;
            codegen_emit_u32(buf, 0U);

            for (l = 0; l < match_count; l++) {
                patch_u32(buf, match_jumps[l], buf->size);
            }
            gen_stmt_list(ctx, br->body, br->body_count);
            codegen_emit_u8(buf, MPLC_OP_JMP);
            if (end_jump_count < 64U) {
                end_jumps[end_jump_count++] = buf->size;
            }
            codegen_emit_u32(buf, 0U);
            patch_u32(buf, skip_jmp, buf->size);
        }

        gen_stmt_list(ctx, c->else_stmts, c->else_count);
        for (b = 0; b < end_jump_count; b++) {
            patch_u32(buf, end_jumps[b], buf->size);
        }
        break;
    }
    case IR_STMT_EXIT:
        codegen_emit_u8(buf, MPLC_OP_JMP);
        if (ctx->loop_depth > 0U) {
            cg_loop_t *loop = &ctx->loops[ctx->loop_depth - 1U];
            if (loop->exit_count < CG_MAX_LOOP_PATCHES) {
                loop->exit_patches[loop->exit_count++] = buf->size;
            }
        }
        codegen_emit_u32(buf, 0U);
        break;
    case IR_STMT_CONTINUE:
        codegen_emit_u8(buf, MPLC_OP_JMP);
        if (ctx->loop_depth > 0U) {
            cg_loop_t *loop = &ctx->loops[ctx->loop_depth - 1U];
            if (loop->continue_count < CG_MAX_LOOP_PATCHES) {
                loop->continue_patches[loop->continue_count++] = buf->size;
            }
        }
        codegen_emit_u32(buf, 0U);
        break;
    case IR_STMT_RETURN:
        codegen_emit_u8(buf, MPLC_OP_RET);
        break;
    case IR_STMT_LABEL:
        if (s->u.jump.label_id < CG_MAX_LABELS) {
            ctx->label_pos[s->u.jump.label_id] = buf->size;
            ctx->label_set[s->u.jump.label_id] = true;
        }
        break;
    case IR_STMT_GOTO:
        if (s->u.jump.cond) {
            gen_expr(ctx, s->u.jump.cond);
            codegen_emit_u8(buf, MPLC_OP_JMP_IF);
            track_pop(buf, 1U);
        } else {
            codegen_emit_u8(buf, MPLC_OP_JMP);
        }
        if (ctx->goto_count < CG_MAX_LABELS) {
            ctx->gotos[ctx->goto_count].patch_pos = buf->size;
            ctx->gotos[ctx->goto_count].label_id = s->u.jump.label_id;
            ctx->goto_count++;
        }
        codegen_emit_u32(buf, 0U);
        break;
    default:
        break;
    }
}

int codegen_module_from_ir(const ir_module_t *mod, codegen_module_t *out)
{
    uint32_t p, s;
    if (!mod || !out) return -1;
    memset(out, 0, sizeof(*out));

    out->pous = (codegen_pou_t *)calloc(mod->pou_count, sizeof(*out->pous));
    if (!out->pous) return -2;
    out->pou_count = mod->pou_count;

    for (p = 0; p < mod->pou_count; p++) {
        const ir_pou_t *ip = &mod->pous[p];
        codegen_pou_t *cp = &out->pous[p];
        cg_ctx_t ctx;
        cp->pou_id = ip->pou_id;
        codegen_buf_init(&cp->code);
        memset(&ctx, 0, sizeof(ctx));
        ctx.buf = &cp->code;
        for (s = 0; s < ip->stmt_count; s++) {
            gen_stmt(&ctx, &ip->stmts[s]);
        }
        codegen_emit_u8(&cp->code, MPLC_OP_RET);
        /* Resolve LD network jumps. Unresolved labels jump to POU end. */
        for (s = 0; s < ctx.goto_count; s++) {
            uint16_t id = ctx.gotos[s].label_id;
            uint32_t target = (id < CG_MAX_LABELS && ctx.label_set[id])
                                  ? ctx.label_pos[id]
                                  : cp->code.size - 1U;
            patch_u32(&cp->code, ctx.gotos[s].patch_pos, target);
        }
    }
    return 0;
}

void codegen_module_free(codegen_module_t *mod)
{
    uint32_t i;
    if (!mod) return;
    for (i = 0; i < mod->pou_count; i++) {
        codegen_buf_free(&mod->pous[i].code);
    }
    free(mod->pous);
    memset(mod, 0, sizeof(*mod));
}
