/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ir.h"
#include "mplc/stdlib.h"
#include <stdlib.h>
#include <string.h>

static ir_loc_t g_loc;

void ir_set_loc(uint32_t line, int32_t element)
{
    g_loc.line = line;
    g_loc.element = element;
}

ir_loc_t ir_get_loc(void)
{
    return g_loc;
}

static ir_expr_t *alloc_expr(void)
{
    ir_expr_t *e = (ir_expr_t *)calloc(1, sizeof(*e));
    if (e) {
        e->loc = g_loc;
    }
    return e;
}

ir_expr_t *ir_expr_literal_bool(bool v)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = MPLC_TYPE_BOOL;
    e->u.lit_bool = v;
    return e;
}

ir_expr_t *ir_expr_literal_i32(int32_t v)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = MPLC_TYPE_DINT;
    e->u.lit_i32 = v;
    return e;
}

ir_expr_t *ir_expr_literal_typed_i32(int32_t v, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = type;
    e->u.lit_i32 = v;
    return e;
}

ir_expr_t *ir_expr_literal_i64(int64_t v, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = type;
    e->u.lit_i64 = v;
    return e;
}

ir_expr_t *ir_expr_literal_r64(double v, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = type;
    e->u.lit_r64 = v;
    return e;
}

ir_expr_t *ir_expr_literal_str(uint32_t data_offset, uint32_t cap)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LITERAL;
    e->type = MPLC_TYPE_STRING;
    e->str_cap = cap;
    e->u.var_offset = data_offset;
    return e;
}

ir_expr_t *ir_expr_inst_var(uint32_t offset, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_INST_VAR;
    e->type = type;
    e->u.var_offset = offset;
    return e;
}

ir_expr_t *ir_expr_bit(uint32_t offset, uint8_t bit)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_BIT;
    e->type = MPLC_TYPE_BOOL;
    e->u.bit.offset = offset;
    e->u.bit.bit = bit;
    return e;
}

ir_expr_t *ir_expr_conv(ir_expr_t *expr, mplc_type_t src, mplc_type_t dst)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_CONV;
    e->type = dst;
    e->left = expr;
    e->u.conv.src_type = (uint8_t)src;
    e->u.conv.dst_type = (uint8_t)dst;
    return e;
}

ir_expr_t *ir_expr_load_ind(ir_expr_t *addr, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_LOAD_IND;
    e->type = type;
    e->left = addr;
    return e;
}

ir_expr_t *ir_expr_native_fn(uint16_t fn_id, ir_expr_t **args, int argc, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_NATIVE_FN;
    e->type = type;
    e->u.native_fn.fn_id = fn_id;
    e->u.native_fn.argc = (uint8_t)argc;
    e->u.native_fn.args = args;
    return e;
}

ir_expr_t *ir_expr_inst_base(void)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_INST_BASE;
    e->type = MPLC_TYPE_DINT;
    return e;
}

ir_expr_t *ir_expr_select(ir_expr_t *cond, ir_expr_t *a, ir_expr_t *b, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_SELECT;
    e->type = type;
    e->u.select.cond = cond;
    e->u.select.a = a;
    e->u.select.b = b;
    return e;
}

ir_expr_t *ir_expr_fb_field(mplc_native_fb_t fb, int32_t inst_off, uint8_t field,
                            mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_FB_FIELD;
    e->type = type;
    e->u.fb_field.fb_type = fb;
    e->u.fb_field.instance_offset = inst_off;
    e->u.fb_field.field = field;
    return e;
}

ir_expr_t *ir_expr_call(uint16_t pou_id, bool is_fb, ir_expr_t *inst_addr,
                        ir_stmt_t *arg_stores, uint32_t arg_store_count,
                        ir_stmt_t *out_stores, uint32_t out_store_count,
                        ir_expr_t *result, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_CALL;
    e->type = type;
    e->u.call.pou_id = pou_id;
    e->u.call.is_fb = is_fb;
    e->u.call.inst_addr = inst_addr;
    e->u.call.arg_stores = arg_stores;
    e->u.call.arg_store_count = arg_store_count;
    e->u.call.out_stores = out_stores;
    e->u.call.out_store_count = out_store_count;
    e->u.call.result = result;
    return e;
}

ir_expr_t *ir_expr_var(uint32_t offset, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_VAR;
    e->type = type;
    e->u.var_offset = offset;
    return e;
}

ir_expr_t *ir_expr_io(uint16_t index, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_IO;
    e->type = type;
    e->u.io_index = index;
    return e;
}

ir_expr_t *ir_expr_binop(ir_binop_t op, ir_expr_t *l, ir_expr_t *r, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_BINOP;
    e->type = type;
    e->left = l;
    e->right = r;
    e->u.binop = op;
    return e;
}

ir_expr_t *ir_expr_unop(ir_unop_t op, ir_expr_t *expr, mplc_type_t type)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_UNOP;
    e->type = type;
    e->left = expr;
    e->u.unop = op;
    return e;
}

ir_expr_t *ir_expr_call_native_fb(mplc_native_fb_t fb, int32_t inst_off, ir_expr_t **params, int n)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_CALL_NATIVE_FB;
    e->type = MPLC_TYPE_BOOL;
    e->u.native_fb.fb_type = fb;
    e->u.native_fb.instance_offset = inst_off;
    e->u.native_fb.param_count = n;
    e->u.native_fb.params = params;
    return e;
}

ir_expr_t *ir_expr_fb_output(mplc_native_fb_t fb, int32_t inst_off, uint8_t output_index)
{
    ir_expr_t *e = alloc_expr();
    if (!e) return NULL;
    e->kind = IR_EXPR_FB_OUTPUT;
    e->type = MPLC_TYPE_BOOL;
    e->u.fb_output.fb_type = fb;
    e->u.fb_output.instance_offset = inst_off;
    e->u.fb_output.output_index = output_index;
    return e;
}

void ir_module_init(ir_module_t *mod)
{
    memset(mod, 0, sizeof(*mod));
    mod->default_cycle_us = 10000U;
}

void ir_module_free(ir_module_t *mod)
{
    uint32_t i;
    free(mod->pous);
    free(mod->globals);
    free(mod->fb_instances);
    free(mod->retain_ranges);
    for (i = 0; i < mod->init_data_count; i++) {
        free(mod->init_data[i].bytes);
    }
    free(mod->init_data);
    free(mod->symbols);
    free(mod->elements);
    memset(mod, 0, sizeof(*mod));
}

int ir_module_add_retain_range(ir_module_t *mod, uint32_t offset, uint32_t size)
{
    ir_retain_range_t *nr;
    if (!mod || size == 0U) return -1;
    /* Merge with previous range when contiguous. */
    if (mod->retain_range_count > 0U) {
        ir_retain_range_t *last = &mod->retain_ranges[mod->retain_range_count - 1U];
        if (last->offset + last->size == offset) {
            last->size += size;
            return 0;
        }
    }
    nr = (ir_retain_range_t *)realloc(mod->retain_ranges,
                                      (mod->retain_range_count + 1U) * sizeof(*nr));
    if (!nr) return -2;
    mod->retain_ranges = nr;
    mod->retain_ranges[mod->retain_range_count].offset = offset;
    mod->retain_ranges[mod->retain_range_count].size = size;
    mod->retain_range_count++;
    return 0;
}

int ir_module_add_init_data(ir_module_t *mod, uint32_t offset,
                            const uint8_t *bytes, uint32_t size)
{
    ir_init_data_t *nd;
    uint8_t *copy;
    if (!mod || !bytes || size == 0U) return -1;
    copy = (uint8_t *)malloc(size);
    if (!copy) return -2;
    memcpy(copy, bytes, size);
    nd = (ir_init_data_t *)realloc(mod->init_data,
                                   (mod->init_data_count + 1U) * sizeof(*nd));
    if (!nd) {
        free(copy);
        return -2;
    }
    mod->init_data = nd;
    mod->init_data[mod->init_data_count].offset = offset;
    mod->init_data[mod->init_data_count].size = size;
    mod->init_data[mod->init_data_count].bytes = copy;
    mod->init_data_count++;
    return 0;
}

int ir_module_add_pou(ir_module_t *mod, const ir_pou_t *pou)
{
    ir_pou_t *np;
    if (!mod || !pou) return -1;
    np = (ir_pou_t *)realloc(mod->pous, (mod->pou_count + 1U) * sizeof(*np));
    if (!np) return -2;
    mod->pous = np;
    mod->pous[mod->pou_count++] = *pou;
    return 0;
}

int ir_module_add_global(ir_module_t *mod, const ir_var_t *var)
{
    ir_var_t *nv;
    if (!mod || !var) return -1;
    nv = (ir_var_t *)realloc(mod->globals, (mod->global_count + 1U) * sizeof(*nv));
    if (!nv) return -2;
    mod->globals = nv;
    mod->globals[mod->global_count++] = *var;
    return 0;
}

int ir_module_add_fb_instance(ir_module_t *mod, mplc_native_fb_t fb_type,
                              int32_t instance_offset, uint16_t instance_id)
{
    ir_fb_instance_t *ni;
    if (!mod) return -1;
    ni = (ir_fb_instance_t *)realloc(mod->fb_instances,
                                     (mod->fb_instance_count + 1U) * sizeof(*ni));
    if (!ni) return -2;
    mod->fb_instances = ni;
    ni = &mod->fb_instances[mod->fb_instance_count];
    ni->fb_type = fb_type;
    ni->instance_offset = instance_offset;
    ni->instance_id = instance_id;
    mod->fb_instance_count++;
    if ((uint32_t)instance_offset + mplc_stdlib_instance_size(fb_type) > mod->fb_arena_size) {
        mod->fb_arena_size = (uint32_t)instance_offset + mplc_stdlib_instance_size(fb_type);
    }
    return 0;
}

int ir_module_add_symbol(ir_module_t *mod, const ir_symbol_t *symbol)
{
    ir_symbol_t *p = (ir_symbol_t *)realloc(mod->symbols,
                                            (mod->symbol_count + 1U) * sizeof(*p));
    if (!p) return -1;
    mod->symbols = p;
    p[mod->symbol_count++] = *symbol;
    return 0;
}

int ir_module_add_element(ir_module_t *mod, const ir_element_t *element)
{
    ir_element_t *p = (ir_element_t *)realloc(mod->elements,
                                              (mod->element_count + 1U) * sizeof(*p));
    if (!p) return -1;
    mod->elements = p;
    p[mod->element_count++] = *element;
    return 0;
}
