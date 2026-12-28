/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * IEC 61131-3 Structured Text frontend.
 *
 * Implements the ST language: all elementary types, derived types
 * (enumerations, subranges, aliases, arrays, structures), literals
 * (typed, based, real, duration, date/time, string), full statement set
 * (IF/CASE/FOR/WHILE/REPEAT/EXIT/CONTINUE/RETURN), IEC operator
 * precedence, the standard function library, standard function blocks,
 * and user-defined PROGRAM / FUNCTION / FUNCTION_BLOCK POUs.
 *
 * Memory model: all variables (globals and POU statics) live in the
 * single data segment. Functions use statically allocated locals
 * (recursion is rejected, as required by the standard). FUNCTION_BLOCK
 * instances are data-segment blocks addressed instance-relative inside
 * the FB body.
 */

#include "st_parser.h"
#include "st_lexer.h"
#include "../../semantic/semantic.h"
#include "mplc/stdlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>
#include <math.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif

#define ST_MAX_TYPES        128
#define ST_MAX_VARS         1024
#define ST_MAX_POUS         128
#define ST_MAX_FIELDS       64
#define ST_MAX_ENUM_VALUES  256
#define ST_MAX_DIMS         3
#define ST_M_REGION_SIZE    512U
#define ST_TEMP_STR_CAP     255U

/* ------------------------------------------------------------------ */
/* Type registry                                                       */
/* ------------------------------------------------------------------ */

typedef enum {
    ST_TYPE_ELEM,     /* elementary (incl. STRING with cap) */
    ST_TYPE_ENUM,
    ST_TYPE_SUBRANGE,
    ST_TYPE_ARRAY,
    ST_TYPE_STRUCT,
    ST_TYPE_FB        /* user FUNCTION_BLOCK used as a type */
} st_type_kind_t;

typedef struct st_type st_type_t;

typedef struct {
    char       name[64];
    st_type_t *type;
    uint32_t   offset;
} st_field_t;

struct st_type {
    char            name[64];
    st_type_kind_t  kind;
    mplc_type_t     elem;      /* elementary base (ELEM/ENUM/SUBRANGE) */
    uint32_t        size;
    uint32_t        align;
    uint32_t        str_cap;   /* STRING capacity (chars) */
    /* ARRAY */
    st_type_t      *base;
    int32_t         lo[ST_MAX_DIMS];
    int32_t         hi[ST_MAX_DIMS];
    int             ndims;
    /* STRUCT */
    st_field_t      fields[ST_MAX_FIELDS];
    uint32_t        field_count;
    /* SUBRANGE */
    int64_t         range_lo, range_hi;
    /* FB */
    int             pou_index; /* into ctx->pous */
};

/* ------------------------------------------------------------------ */
/* Enum values (global namespace, as named constants)                  */
/* ------------------------------------------------------------------ */

typedef struct {
    char        name[64];
    st_type_t  *type;
    int64_t     value;
} st_enum_val_t;

/* ------------------------------------------------------------------ */
/* Variables                                                           */
/* ------------------------------------------------------------------ */

typedef enum {
    ST_VC_LOCAL,
    ST_VC_INPUT,
    ST_VC_OUTPUT,
    ST_VC_INOUT,
    ST_VC_TEMP,
    ST_VC_GLOBAL
} st_var_class_t;

typedef struct {
    char        name[64];
    st_type_t  *type;
    st_var_class_t vclass;
    uint32_t    offset;        /* absolute, or instance-relative if inst_rel */
    bool        inst_rel;
    bool        constant;
    bool        retain;
    bool        has_const_val;
    int64_t     const_i64;
    double      const_r64;
    /* direct-address binding */
    mplc_io_direction_t dir;   /* MPLC_IO_MEM for plain memory */
    uint16_t    io_slot;       /* LOAD_IO/STORE_IO slot when dir != MEM */
    bool        is_bit;        /* %MX bit access */
    uint8_t     bit;
    /* native FB instance */
    int         native_fb;     /* -1 or mplc_native_fb_t */
    int32_t     native_off;    /* fb arena offset (static instances) */
    uint32_t    slot_member;   /* inst-rel slot holding arena offset (FB members) */
    uint16_t    channel;       /* emitted channel when dir != MEM */
    uint32_t    line;          /* declaration */
} st_var_t;

typedef struct {
    st_var_t vars[ST_MAX_VARS];
    uint32_t count;
} st_scope_t;

/* ------------------------------------------------------------------ */
/* POU signatures                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    char          name[64];
    ir_pou_kind_t kind;
    uint16_t      pou_id;
    st_type_t    *return_type;   /* FUNCTION result */
    uint32_t      result_offset; /* abs offset of result var */
    st_scope_t    scope;         /* params + locals (for calls/member access) */
    uint32_t      instance_size; /* FB layout size */
    uint32_t      instance_align;
    bool          parsed;
} st_pou_info_t;

/* ------------------------------------------------------------------ */
/* Parser context                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    st_token_list_t toks;
    uint32_t        pos;
    const char     *file;
    diag_ctx_t     *diag;
    ir_module_t    *mod;
    sym_table_t    *globals;      /* linker view: io entries + data size */

    st_type_t       types[ST_MAX_TYPES];
    uint32_t        type_count;
    st_enum_val_t   enum_vals[ST_MAX_ENUM_VALUES];
    uint32_t        enum_val_count;

    st_scope_t      global_scope;
    st_pou_info_t   pous[ST_MAX_POUS];
    uint32_t        pou_count;

    /* current POU being parsed */
    st_pou_info_t  *cur_pou;
    bool            in_fb_body;

    /* hidden init program statements */
    ir_stmt_t      *init_stmts;
    uint32_t        init_count;

    /* %M region */
    uint32_t        m_region_base;
    bool            m_region_used;

    /* native FB arena cursor */
    uint32_t        fb_arena_cursor;

    uint32_t        line_base;    /* added to token lines (ST inside XML) */
    int             error;
} st_ctx_t;

static void st_err(st_ctx_t *ctx, const char *fmt, ...);

/* ------------------------------------------------------------------ */
/* Token helpers                                                       */
/* ------------------------------------------------------------------ */

static const st_token_t *peek_n(st_ctx_t *ctx, uint32_t n)
{
    uint32_t idx = ctx->pos + n;
    if (idx >= ctx->toks.count) {
        idx = ctx->toks.count - 1U; /* EOF token */
    }
    return &ctx->toks.toks[idx];
}

static const st_token_t *peek(st_ctx_t *ctx)
{
    return peek_n(ctx, 0);
}

static const st_token_t *advance(st_ctx_t *ctx)
{
    const st_token_t *t = peek(ctx);
    ir_set_loc(t->line + ctx->line_base, 0);
    if (ctx->pos + 1U < ctx->toks.count) {
        ctx->pos++;
    }
    return t;
}

static uint32_t cur_line(st_ctx_t *ctx)
{
    return peek(ctx)->line;
}

static bool at_kw(st_ctx_t *ctx, const char *kw)
{
    const st_token_t *t = peek(ctx);
    return t->kind == ST_TOK_IDENT && strcasecmp(t->text, kw) == 0;
}

static bool accept_kw(st_ctx_t *ctx, const char *kw)
{
    if (at_kw(ctx, kw)) {
        advance(ctx);
        return true;
    }
    return false;
}

static bool expect_kw(st_ctx_t *ctx, const char *kw)
{
    if (!accept_kw(ctx, kw)) {
        st_err(ctx, "Expected '%s' but found '%s'", kw, peek(ctx)->text);
        return false;
    }
    return true;
}

static bool at_sym(st_ctx_t *ctx, const char *sym)
{
    const st_token_t *t = peek(ctx);
    return t->kind == ST_TOK_SYMBOL && strcmp(t->text, sym) == 0;
}

static bool accept_sym(st_ctx_t *ctx, const char *sym)
{
    if (at_sym(ctx, sym)) {
        advance(ctx);
        return true;
    }
    return false;
}

static bool expect_sym(st_ctx_t *ctx, const char *sym)
{
    if (!accept_sym(ctx, sym)) {
        st_err(ctx, "Expected '%s' but found '%s'", sym, peek(ctx)->text);
        return false;
    }
    return true;
}

static void st_err(st_ctx_t *ctx, const char *fmt, ...)
{
    char msg[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);
    diag_emit(ctx->diag, DIAG_ERROR, ctx->file, cur_line(ctx), "%s", msg);
    ctx->error = 1;
}

/* ------------------------------------------------------------------ */
/* Reserved keywords (cannot be identifiers)                            */
/* ------------------------------------------------------------------ */

static const char *g_keywords[] = {
    "IF", "THEN", "ELSIF", "ELSE", "END_IF", "CASE", "OF", "END_CASE",
    "FOR", "TO", "BY", "DO", "END_FOR", "WHILE", "END_WHILE",
    "REPEAT", "UNTIL", "END_REPEAT", "EXIT", "CONTINUE", "RETURN",
    "AND", "OR", "XOR", "NOT", "MOD", "TRUE", "FALSE",
    "VAR", "VAR_INPUT", "VAR_OUTPUT", "VAR_IN_OUT", "VAR_TEMP",
    "VAR_GLOBAL", "VAR_EXTERNAL", "END_VAR", "CONSTANT", "RETAIN",
    "NON_RETAIN", "AT", "PROGRAM", "END_PROGRAM", "FUNCTION",
    "END_FUNCTION", "FUNCTION_BLOCK", "END_FUNCTION_BLOCK",
    "TYPE", "END_TYPE", "STRUCT", "END_STRUCT", "ARRAY"
};

static bool is_keyword(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof(g_keywords) / sizeof(g_keywords[0]); i++) {
        if (strcasecmp(name, g_keywords[i]) == 0) {
            return true;
        }
    }
    return false;
}

/* ------------------------------------------------------------------ */
/* Type registry                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *name;
    mplc_type_t type;
} st_elem_name_t;

static const st_elem_name_t g_elem_names[] = {
    { "BOOL", MPLC_TYPE_BOOL },
    { "SINT", MPLC_TYPE_SINT },
    { "INT", MPLC_TYPE_INT },
    { "DINT", MPLC_TYPE_DINT },
    { "LINT", MPLC_TYPE_LINT },
    { "USINT", MPLC_TYPE_USINT },
    { "UINT", MPLC_TYPE_UINT },
    { "UDINT", MPLC_TYPE_UDINT },
    { "ULINT", MPLC_TYPE_ULINT },
    { "REAL", MPLC_TYPE_REAL },
    { "LREAL", MPLC_TYPE_LREAL },
    { "BYTE", MPLC_TYPE_BYTE },
    { "WORD", MPLC_TYPE_WORD },
    { "DWORD", MPLC_TYPE_DWORD },
    { "LWORD", MPLC_TYPE_LWORD },
    { "TIME", MPLC_TYPE_TIME },
    { "LTIME", MPLC_TYPE_TIME },
    { "DATE", MPLC_TYPE_DATE },
    { "TOD", MPLC_TYPE_TOD },
    { "TIME_OF_DAY", MPLC_TYPE_TOD },
    { "DT", MPLC_TYPE_DT },
    { "DATE_AND_TIME", MPLC_TYPE_DT },
    { "STRING", MPLC_TYPE_STRING },
    { "CHAR", MPLC_TYPE_CHAR }
};

static bool elem_name_lookup(const char *name, mplc_type_t *out)
{
    size_t i;
    for (i = 0; i < sizeof(g_elem_names) / sizeof(g_elem_names[0]); i++) {
        if (strcasecmp(name, g_elem_names[i].name) == 0) {
            *out = g_elem_names[i].type;
            return true;
        }
    }
    return false;
}

static uint32_t elem_align(mplc_type_t t)
{
    uint32_t sz = mplc_type_mem_size(t);
    if (sz == 0U) {
        return 1U; /* STRING */
    }
    return sz;
}

static st_type_t *type_new(st_ctx_t *ctx)
{
    if (ctx->type_count >= ST_MAX_TYPES) {
        st_err(ctx, "Too many types");
        return NULL;
    }
    memset(&ctx->types[ctx->type_count], 0, sizeof(st_type_t));
    return &ctx->types[ctx->type_count++];
}

static st_type_t *type_find(st_ctx_t *ctx, const char *name)
{
    uint32_t i;
    for (i = 0; i < ctx->type_count; i++) {
        if (strcasecmp(ctx->types[i].name, name) == 0) {
            return &ctx->types[i];
        }
    }
    return NULL;
}

/* Get (or create) the canonical elementary type instance. */
static st_type_t *type_elem(st_ctx_t *ctx, mplc_type_t elem)
{
    char name[32];
    st_type_t *t;
    uint32_t i;
    snprintf(name, sizeof(name), "@%d", (int)elem);
    for (i = 0; i < ctx->type_count; i++) {
        if (ctx->types[i].kind == ST_TYPE_ELEM && ctx->types[i].elem == elem &&
            strcmp(ctx->types[i].name, name) == 0) {
            return &ctx->types[i];
        }
    }
    t = type_new(ctx);
    if (!t) return NULL;
    strncpy(t->name, name, sizeof(t->name) - 1U);
    t->kind = ST_TYPE_ELEM;
    t->elem = elem;
    if (elem == MPLC_TYPE_STRING) {
        t->str_cap = MPLC_STRING_DEFAULT_LEN;
        t->size = MPLC_STRING_DEFAULT_LEN + 1U;
        t->align = 1U;
    } else {
        t->size = mplc_type_mem_size(elem);
        t->align = elem_align(elem);
    }
    return t;
}

static st_type_t *type_string_cap(st_ctx_t *ctx, uint32_t cap)
{
    char name[32];
    st_type_t *t;
    uint32_t i;
    if (cap > ST_TEMP_STR_CAP) {
        cap = ST_TEMP_STR_CAP;
    }
    snprintf(name, sizeof(name), "@STR%u", cap);
    for (i = 0; i < ctx->type_count; i++) {
        if (strcmp(ctx->types[i].name, name) == 0) {
            return &ctx->types[i];
        }
    }
    t = type_new(ctx);
    if (!t) return NULL;
    strncpy(t->name, name, sizeof(t->name) - 1U);
    t->kind = ST_TYPE_ELEM;
    t->elem = MPLC_TYPE_STRING;
    t->str_cap = cap;
    t->size = cap + 1U;
    t->align = 1U;
    return t;
}

/* Effective elementary type of a (possibly derived) type. */
static mplc_type_t type_effective(const st_type_t *t)
{
    while (t) {
        switch (t->kind) {
        case ST_TYPE_ELEM:
        case ST_TYPE_ENUM:
        case ST_TYPE_SUBRANGE:
            return t->elem;
        default:
            return MPLC_TYPE_DINT; /* arrays/structs have no scalar type */
        }
    }
    return MPLC_TYPE_DINT;
}

static bool type_is_scalar(const st_type_t *t)
{
    return t && (t->kind == ST_TYPE_ELEM || t->kind == ST_TYPE_ENUM ||
                 t->kind == ST_TYPE_SUBRANGE);
}

static bool type_is_string(const st_type_t *t)
{
    return type_is_scalar(t) && type_effective(t) == MPLC_TYPE_STRING;
}

/* ------------------------------------------------------------------ */
/* Data allocation                                                     */
/* ------------------------------------------------------------------ */

static uint32_t align_up(uint32_t v, uint32_t a)
{
    if (a == 0U) a = 1U;
    return (v + a - 1U) & ~(a - 1U);
}

static uint32_t alloc_data(st_ctx_t *ctx, uint32_t size, uint32_t align)
{
    uint32_t off = align_up(ctx->globals->data_size, align);
    ctx->globals->data_size = off + size;
    return off;
}

static uint16_t register_io_entry(st_ctx_t *ctx, const char *name, mplc_type_t type,
                                  mplc_io_direction_t dir, uint16_t io_index,
                                  uint32_t offset)
{
    sym_table_t *tab = ctx->globals;
    sym_entry_t *e;
    e = (sym_entry_t *)realloc(tab->entries, (tab->count + 1U) * sizeof(*e));
    if (!e) {
        st_err(ctx, "Out of memory");
        return 0U;
    }
    tab->entries = e;
    e = &tab->entries[tab->count];
    memset(e, 0, sizeof(*e));
    strncpy(e->name, name, sizeof(e->name) - 1U);
    e->type = type;
    e->direction = dir;
    e->io_index = io_index;
    e->io_slot = (uint16_t)tab->count;
    e->offset = offset;
    tab->count++;
    return e->io_slot;
}

/* ------------------------------------------------------------------ */
/* Scopes                                                              */
/* ------------------------------------------------------------------ */

static st_var_t *scope_add(st_ctx_t *ctx, st_scope_t *scope, const char *name)
{
    uint32_t i;
    if (scope->count >= ST_MAX_VARS) {
        st_err(ctx, "Too many variables");
        return NULL;
    }
    for (i = 0; i < scope->count; i++) {
        if (strcasecmp(scope->vars[i].name, name) == 0) {
            st_err(ctx, "Duplicate variable '%s'", name);
            return NULL;
        }
    }
    memset(&scope->vars[scope->count], 0, sizeof(st_var_t));
    strncpy(scope->vars[scope->count].name, name,
            sizeof(scope->vars[scope->count].name) - 1U);
    scope->vars[scope->count].native_fb = -1;
    scope->vars[scope->count].dir = MPLC_IO_MEM;
    return &scope->vars[scope->count++];
}

static st_var_t *scope_find(st_scope_t *scope, const char *name)
{
    uint32_t i;
    for (i = 0; i < scope->count; i++) {
        if (strcasecmp(scope->vars[i].name, name) == 0) {
            return &scope->vars[i];
        }
    }
    return NULL;
}

static st_var_t *var_lookup(st_ctx_t *ctx, const char *name)
{
    st_var_t *v = NULL;
    if (ctx->cur_pou) {
        v = scope_find(&ctx->cur_pou->scope, name);
    }
    if (!v) {
        v = scope_find(&ctx->global_scope, name);
    }
    return v;
}

static st_enum_val_t *enum_val_lookup(st_ctx_t *ctx, const char *name)
{
    uint32_t i;
    for (i = 0; i < ctx->enum_val_count; i++) {
        if (strcasecmp(ctx->enum_vals[i].name, name) == 0) {
            return &ctx->enum_vals[i];
        }
    }
    return NULL;
}

static st_pou_info_t *pou_lookup(st_ctx_t *ctx, const char *name)
{
    uint32_t i;
    for (i = 0; i < ctx->pou_count; i++) {
        if (strcasecmp(ctx->pous[i].name, name) == 0) {
            return &ctx->pous[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Native FB catalog                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    const char *pin;
    mplc_type_t type;
} st_natfb_pin_t;

typedef struct {
    const char       *name;
    mplc_native_fb_t  fb;
    st_natfb_pin_t    inputs[5];
    int               input_count;
    /* readable fields: name -> (field id, type) */
    struct { const char *name; uint8_t field; mplc_type_t type; } outputs[3];
    int               output_count;
} st_natfb_desc_t;

static const st_natfb_desc_t g_natfbs[] = {
    { "TON", MPLC_FB_TON,
      { {"IN", MPLC_TYPE_BOOL}, {"PT", MPLC_TYPE_TIME} }, 2,
      { {"Q", 0, MPLC_TYPE_BOOL}, {"ET", 2, MPLC_TYPE_TIME} }, 2 },
    { "TOF", MPLC_FB_TOF,
      { {"IN", MPLC_TYPE_BOOL}, {"PT", MPLC_TYPE_TIME} }, 2,
      { {"Q", 0, MPLC_TYPE_BOOL}, {"ET", 2, MPLC_TYPE_TIME} }, 2 },
    { "TP", MPLC_FB_TP,
      { {"IN", MPLC_TYPE_BOOL}, {"PT", MPLC_TYPE_TIME} }, 2,
      { {"Q", 0, MPLC_TYPE_BOOL}, {"ET", 2, MPLC_TYPE_TIME} }, 2 },
    { "CTU", MPLC_FB_CTU,
      { {"CU", MPLC_TYPE_BOOL}, {"R", MPLC_TYPE_BOOL}, {"PV", MPLC_TYPE_DINT} }, 3,
      { {"Q", 0, MPLC_TYPE_BOOL}, {"CV", 2, MPLC_TYPE_DINT} }, 2 },
    { "CTD", MPLC_FB_CTD,
      { {"CD", MPLC_TYPE_BOOL}, {"LD", MPLC_TYPE_BOOL}, {"PV", MPLC_TYPE_DINT} }, 3,
      { {"Q", 0, MPLC_TYPE_BOOL}, {"CV", 2, MPLC_TYPE_DINT} }, 2 },
    { "CTUD", MPLC_FB_CTUD,
      { {"CU", MPLC_TYPE_BOOL}, {"CD", MPLC_TYPE_BOOL}, {"R", MPLC_TYPE_BOOL},
        {"LD", MPLC_TYPE_BOOL}, {"PV", MPLC_TYPE_DINT} }, 5,
      { {"QU", 0, MPLC_TYPE_BOOL}, {"QD", 1, MPLC_TYPE_BOOL},
        {"CV", 2, MPLC_TYPE_DINT} }, 3 },
    { "R_TRIG", MPLC_FB_R_TRIG,
      { {"CLK", MPLC_TYPE_BOOL} }, 1,
      { {"Q", 0, MPLC_TYPE_BOOL} }, 1 },
    { "F_TRIG", MPLC_FB_F_TRIG,
      { {"CLK", MPLC_TYPE_BOOL} }, 1,
      { {"Q", 0, MPLC_TYPE_BOOL} }, 1 },
    { "SR", MPLC_FB_SR,
      { {"S1", MPLC_TYPE_BOOL}, {"R", MPLC_TYPE_BOOL} }, 2,
      { {"Q1", 0, MPLC_TYPE_BOOL} }, 1 },
    { "RS", MPLC_FB_RS,
      { {"S", MPLC_TYPE_BOOL}, {"R1", MPLC_TYPE_BOOL} }, 2,
      { {"Q1", 0, MPLC_TYPE_BOOL} }, 1 }
};

static const st_natfb_desc_t *natfb_lookup(const char *name)
{
    size_t i;
    for (i = 0; i < sizeof(g_natfbs) / sizeof(g_natfbs[0]); i++) {
        if (strcasecmp(name, g_natfbs[i].name) == 0) {
            return &g_natfbs[i];
        }
    }
    return NULL;
}

static const st_natfb_desc_t *natfb_by_type(mplc_native_fb_t fb)
{
    size_t i;
    for (i = 0; i < sizeof(g_natfbs) / sizeof(g_natfbs[0]); i++) {
        if (g_natfbs[i].fb == fb) {
            return &g_natfbs[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Values                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    ir_expr_t *expr;
    st_type_t *type;
    bool       is_const;
    int64_t    ci;        /* constant (bool/int classes) */
    double     cr;        /* constant (real class) */
    bool       lvalue;    /* expr is a valid assignment target */
    bool       aggregate; /* expr is the address of an array/struct */
} st_val_t;

static st_val_t val_none(st_ctx_t *ctx)
{
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.expr = ir_expr_literal_i32(0);
    v.type = type_elem(ctx, MPLC_TYPE_DINT);
    return v;
}

static st_val_t val_const_int(st_ctx_t *ctx, int64_t value, mplc_type_t type)
{
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.type = type_elem(ctx, type);
    v.is_const = true;
    v.ci = value;
    if (mplc_type_class(type) == MPLC_CLASS_I64) {
        v.expr = ir_expr_literal_i64(value, type);
    } else if (type == MPLC_TYPE_BOOL) {
        v.expr = ir_expr_literal_bool(value != 0);
    } else {
        v.expr = ir_expr_literal_typed_i32((int32_t)value, type);
    }
    return v;
}

static st_val_t val_const_real(st_ctx_t *ctx, double value, mplc_type_t type)
{
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.type = type_elem(ctx, type);
    v.is_const = true;
    v.cr = value;
    v.expr = ir_expr_literal_r64(value, type);
    return v;
}

static st_val_t val_expr(st_ctx_t *ctx, ir_expr_t *e, st_type_t *type)
{
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.expr = e;
    v.type = type ? type : type_elem(ctx, MPLC_TYPE_DINT);
    return v;
}

/* ------------------------------------------------------------------ */
/* Numeric promotion and implicit conversion                           */
/* ------------------------------------------------------------------ */

static bool type_is_any_int(mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_SINT: case MPLC_TYPE_INT: case MPLC_TYPE_DINT:
    case MPLC_TYPE_LINT: case MPLC_TYPE_USINT: case MPLC_TYPE_UINT:
    case MPLC_TYPE_UDINT: case MPLC_TYPE_ULINT: case MPLC_TYPE_BYTE:
    case MPLC_TYPE_WORD: case MPLC_TYPE_DWORD: case MPLC_TYPE_LWORD:
    case MPLC_TYPE_CHAR:
        return true;
    default:
        return false;
    }
}

static bool type_is_real(mplc_type_t t)
{
    return t == MPLC_TYPE_REAL || t == MPLC_TYPE_LREAL;
}

static bool type_is_datetime(mplc_type_t t)
{
    return t == MPLC_TYPE_TIME || t == MPLC_TYPE_DATE ||
           t == MPLC_TYPE_TOD || t == MPLC_TYPE_DT;
}

/* Pick a signed type with at least the given bit width. */
static mplc_type_t signed_of_bits(uint32_t bits)
{
    if (bits <= 8U) return MPLC_TYPE_SINT;
    if (bits <= 16U) return MPLC_TYPE_INT;
    if (bits <= 32U) return MPLC_TYPE_DINT;
    return MPLC_TYPE_LINT;
}

static mplc_type_t unsigned_of_bits(uint32_t bits)
{
    if (bits <= 8U) return MPLC_TYPE_USINT;
    if (bits <= 16U) return MPLC_TYPE_UINT;
    if (bits <= 32U) return MPLC_TYPE_UDINT;
    return MPLC_TYPE_ULINT;
}

static mplc_type_t promote_numeric(mplc_type_t a, mplc_type_t b)
{
    if (a == MPLC_TYPE_LREAL || b == MPLC_TYPE_LREAL) return MPLC_TYPE_LREAL;
    if (type_is_real(a) || type_is_real(b)) {
        mplc_type_t other = type_is_real(a) ? b : a;
        if (type_is_any_int(other) && mplc_type_bits(other) > 32U) {
            return MPLC_TYPE_LREAL;
        }
        return MPLC_TYPE_REAL;
    }
    {
        bool sa = mplc_type_is_signed(a);
        bool sb = mplc_type_is_signed(b);
        uint32_t ba = mplc_type_bits(a);
        uint32_t bb = mplc_type_bits(b);
        uint32_t bmax = ba > bb ? ba : bb;
        if (sa == sb) {
            return sa ? signed_of_bits(bmax) : unsigned_of_bits(bmax);
        }
        /* mixed: choose signed type wide enough for the unsigned operand */
        {
            uint32_t ub = sa ? bb : ba;
            uint32_t need = ub >= 64U ? 64U : (ub * 2U);
            if (need < bmax) need = bmax;
            return signed_of_bits(need);
        }
    }
}

/* Whether an implicit conversion src -> dst is allowed (non-literal). */
static bool implicit_ok(mplc_type_t src, mplc_type_t dst)
{
    if (src == dst) return true;
    if (src == MPLC_TYPE_BOOL || dst == MPLC_TYPE_BOOL) return false;
    if (type_is_datetime(src) || type_is_datetime(dst)) return src == dst;
    if (src == MPLC_TYPE_STRING || dst == MPLC_TYPE_STRING) {
        return src == MPLC_TYPE_STRING && dst == MPLC_TYPE_STRING;
    }
    if (type_is_any_int(src)) {
        if (type_is_real(dst)) return true;
        if (!type_is_any_int(dst)) return false;
        if (mplc_type_is_signed(src) == mplc_type_is_signed(dst)) {
            return mplc_type_bits(dst) >= mplc_type_bits(src);
        }
        /* unsigned -> wider signed */
        return mplc_type_is_signed(dst) &&
               mplc_type_bits(dst) > mplc_type_bits(src);
    }
    if (type_is_real(src)) {
        return dst == MPLC_TYPE_LREAL;
    }
    return false;
}

static bool const_fits(int64_t v, mplc_type_t t)
{
    switch (t) {
    case MPLC_TYPE_SINT: return v >= -128 && v <= 127;
    case MPLC_TYPE_INT: return v >= -32768 && v <= 32767;
    case MPLC_TYPE_DINT: return v >= INT32_MIN && v <= INT32_MAX;
    case MPLC_TYPE_LINT: return true;
    case MPLC_TYPE_USINT: case MPLC_TYPE_BYTE: case MPLC_TYPE_CHAR:
        return v >= 0 && v <= 255;
    case MPLC_TYPE_UINT: case MPLC_TYPE_WORD: return v >= 0 && v <= 65535;
    case MPLC_TYPE_UDINT: case MPLC_TYPE_DWORD: return v >= 0 && v <= 4294967295LL;
    case MPLC_TYPE_ULINT: case MPLC_TYPE_LWORD: return true;
    default: return true;
    }
}

/* Convert value to the requested elementary type, inserting IR_EXPR_CONV
 * or re-typing literals. Reports an error when not implicitly allowed. */
static st_val_t coerce_val(st_ctx_t *ctx, st_val_t val, mplc_type_t want)
{
    mplc_type_t src = type_effective(val.type);

    if (src == want) {
        return val;
    }

    /* Constant folding path */
    if (val.is_const) {
        if (type_is_any_int(src) || src == MPLC_TYPE_BOOL || type_is_datetime(src)) {
            if (type_is_real(want)) {
                return val_const_real(ctx, (double)val.ci, want);
            }
            if (type_is_any_int(want) || type_is_datetime(want) ||
                want == MPLC_TYPE_BOOL) {
                if (type_is_any_int(want) && !const_fits(val.ci, want)) {
                    st_err(ctx, "Constant %lld out of range for %s",
                           (long long)val.ci, "target type");
                    return val;
                }
                return val_const_int(ctx, val.ci, want);
            }
        } else if (type_is_real(src) && type_is_real(want)) {
            return val_const_real(ctx, val.cr, want);
        }
    }

    if (!implicit_ok(src, want)) {
        st_err(ctx, "Cannot implicitly convert type; use explicit conversion");
        return val;
    }

    val.expr = ir_expr_conv(val.expr, src, want);
    val.type = type_elem(ctx, want);
    val.is_const = false;
    return val;
}

/* Explicit conversion (semantics of the *_TO_* standard functions). */
static st_val_t convert_explicit(st_ctx_t *ctx, st_val_t val, mplc_type_t want)
{
    mplc_type_t src = type_effective(val.type);
    if (src == want) {
        return val;
    }
    if (src == MPLC_TYPE_STRING || want == MPLC_TYPE_STRING) {
        st_err(ctx, "STRING conversions are not supported");
        return val;
    }
    if (val.is_const) {
        if (type_is_real(src)) {
            if (type_is_real(want)) return val_const_real(ctx, val.cr, want);
            /* match runtime CONV semantics: round to nearest, ties to even */
            return val_const_int(ctx, (int64_t)nearbyint(val.cr), want);
        }
        if (type_is_real(want)) return val_const_real(ctx, (double)val.ci, want);
        return val_const_int(ctx, val.ci, want);
    }
    val.expr = ir_expr_conv(val.expr, src, want);
    val.type = type_elem(ctx, want);
    return val;
}

/* ------------------------------------------------------------------ */
/* Statement list helpers                                              */
/* ------------------------------------------------------------------ */

static int append_stmt(ir_stmt_t **stmts, uint32_t *count, const ir_stmt_t *st)
{
    ir_stmt_t *tmp = (ir_stmt_t *)realloc(*stmts, (*count + 1U) * sizeof(ir_stmt_t));
    if (!tmp) {
        return -1;
    }
    *stmts = tmp;
    (*stmts)[*count] = *st;
    (*count)++;
    return 0;
}

static void init_append(st_ctx_t *ctx, const ir_stmt_t *st)
{
    append_stmt(&ctx->init_stmts, &ctx->init_count, st);
}

/* Allocate a hidden temporary variable, returns absolute offset. */
static uint32_t alloc_temp(st_ctx_t *ctx, mplc_type_t type)
{
    uint32_t sz = mplc_type_mem_size(type);
    if (sz == 0U) {
        sz = ST_TEMP_STR_CAP + 1U;
    }
    return alloc_data(ctx, sz, elem_align(type));
}

static uint32_t alloc_temp_string(st_ctx_t *ctx)
{
    return alloc_data(ctx, ST_TEMP_STR_CAP + 1U, 1U);
}

/* Pool a string literal into initialized data; returns value. */
static st_val_t string_literal_val(st_ctx_t *ctx, const uint8_t *bytes, uint32_t len)
{
    uint8_t buf[MPLC_ST_TOKEN_TEXT_MAX + 1U];
    uint32_t off;
    st_val_t v;
    if (len > 255U) {
        len = 255U;
    }
    buf[0] = (uint8_t)len;
    memcpy(buf + 1, bytes, len);
    off = alloc_data(ctx, len + 1U, 1U);
    ir_module_add_init_data(ctx->mod, off, buf, len + 1U);
    memset(&v, 0, sizeof(v));
    v.expr = ir_expr_literal_str(off, len);
    v.type = type_string_cap(ctx, len);
    return v;
}

/* ------------------------------------------------------------------ */
/* Variable references                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    st_var_t  *base;
    st_type_t *type;         /* current resolved type */
    uint32_t   static_off;   /* accumulated static offset */
    bool       inst_rel;
    ir_expr_t *dyn_addr;     /* absolute address expr (when dynamic) */
    bool       is_io;
    bool       is_bit;
    uint8_t    bit;
    /* native FB instance state */
    bool       is_natfb;
    const st_natfb_desc_t *natfb;
    ir_expr_t *natfb_addr;   /* dynamic arena offset expr, or NULL (const) */
    int32_t    natfb_off;    /* static arena offset */
    /* user FB instance */
    st_pou_info_t *fbinfo;
} st_ref_t;

static ir_expr_t *ref_addr_expr(st_ctx_t *ctx, const st_ref_t *ref)
{
    (void)ctx;
    if (ref->dyn_addr) {
        return ref->dyn_addr;
    }
    if (ref->inst_rel) {
        return ir_expr_binop(IR_BIN_ADD, ir_expr_inst_base(),
                             ir_expr_literal_i32((int32_t)ref->static_off),
                             MPLC_TYPE_DINT);
    }
    return ir_expr_literal_i32((int32_t)ref->static_off);
}

/* Turn a resolved reference into a readable value / assignable lvalue. */
static st_val_t ref_materialize(st_ctx_t *ctx, const st_ref_t *ref)
{
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.type = ref->type;

    if (ref->is_natfb || ref->fbinfo) {
        st_err(ctx, "Function block instance cannot be used as a value");
        return val_none(ctx);
    }
    if (!type_is_scalar(ref->type)) {
        v.expr = ref_addr_expr(ctx, ref);
        v.aggregate = true;
        return v;
    }
    {
        mplc_type_t eff = type_effective(ref->type);
        if (ref->dyn_addr) {
            v.expr = ir_expr_load_ind(ref->dyn_addr, eff);
        } else if (ref->is_io) {
            v.expr = ir_expr_io(ref->base->io_slot, eff);
        } else if (ref->is_bit) {
            v.expr = ir_expr_bit(ref->static_off, ref->bit);
        } else if (ref->inst_rel) {
            v.expr = ir_expr_inst_var(ref->static_off, eff);
        } else {
            v.expr = ir_expr_var(ref->static_off, eff);
        }
        if (eff == MPLC_TYPE_STRING && v.expr) {
            v.expr->str_cap = ref->type->str_cap;
        }
        v.lvalue = true;
        return v;
    }
}

/* Force the reference into dynamic-address form. */
static void ref_make_dynamic(st_ctx_t *ctx, st_ref_t *ref)
{
    if (!ref->dyn_addr) {
        ref->dyn_addr = ref_addr_expr(ctx, ref);
        ref->static_off = 0U;
        ref->inst_rel = false;
    }
}

static st_val_t parse_expr_val(st_ctx_t *ctx);

/* Apply array indexing: ref currently ARRAY type, '[' consumed. */
static void ref_index(st_ctx_t *ctx, st_ref_t *ref)
{
    st_type_t *arr = ref->type;
    int dim = 0;
    if (!arr || arr->kind != ST_TYPE_ARRAY) {
        st_err(ctx, "Subscript on non-array");
        return;
    }
    for (;;) {
        st_val_t idx = parse_expr_val(ctx);
        uint32_t stride;
        int d;
        if (dim >= arr->ndims) {
            st_err(ctx, "Too many array subscripts");
            return;
        }
        stride = arr->base->size;
        for (d = arr->ndims - 1; d > dim; d--) {
            stride *= (uint32_t)(arr->hi[d] - arr->lo[d] + 1);
        }
        if (idx.is_const && !ref->dyn_addr) {
            if (idx.ci < arr->lo[dim] || idx.ci > arr->hi[dim]) {
                st_err(ctx, "Array index %lld out of bounds [%d..%d]",
                       (long long)idx.ci, arr->lo[dim], arr->hi[dim]);
                return;
            }
            ref->static_off += (uint32_t)(idx.ci - arr->lo[dim]) * stride;
        } else {
            ir_expr_t *iexpr;
            idx = coerce_val(ctx, idx, MPLC_TYPE_DINT);
            iexpr = idx.expr;
            if (arr->lo[dim] != 0) {
                iexpr = ir_expr_binop(IR_BIN_SUB, iexpr,
                                      ir_expr_literal_i32(arr->lo[dim]),
                                      MPLC_TYPE_DINT);
            }
            iexpr = ir_expr_binop(IR_BIN_MUL, iexpr,
                                  ir_expr_literal_i32((int32_t)stride),
                                  MPLC_TYPE_DINT);
            ref_make_dynamic(ctx, ref);
            ref->dyn_addr = ir_expr_binop(IR_BIN_ADD, ref->dyn_addr, iexpr,
                                          MPLC_TYPE_DINT);
        }
        dim++;
        if (accept_sym(ctx, ",")) {
            continue;
        }
        break;
    }
    expect_sym(ctx, "]");
    if (dim != arr->ndims) {
        st_err(ctx, "Expected %d array subscripts", arr->ndims);
        return;
    }
    ref->type = arr->base;
    /* If element itself is a user FB, keep fbinfo */
    if (ref->type && ref->type->kind == ST_TYPE_FB) {
        ref->fbinfo = &ctx->pous[ref->type->pou_index];
    }
}

/* Resolve a variable path starting from an identifier (already consumed). */
static int ref_resolve(st_ctx_t *ctx, const char *name, st_ref_t *ref)
{
    st_var_t *v = var_lookup(ctx, name);
    memset(ref, 0, sizeof(*ref));
    if (!v) {
        return -1;
    }
    ref->base = v;
    ref->type = v->type;
    ref->static_off = v->offset;
    ref->inst_rel = v->inst_rel;
    ref->is_io = v->dir != MPLC_IO_MEM;
    ref->is_bit = v->is_bit;
    ref->bit = v->bit;
    if (v->native_fb >= 0) {
        ref->is_natfb = true;
        ref->natfb = natfb_by_type((mplc_native_fb_t)v->native_fb);
        if (v->inst_rel) {
            /* arena offset stored in the instance slot member */
            ref->natfb_addr = ir_expr_inst_var(v->slot_member, MPLC_TYPE_DINT);
        } else if (v->slot_member != 0U) {
            ref->natfb_addr = ir_expr_var(v->slot_member, MPLC_TYPE_DINT);
        } else {
            ref->natfb_off = v->native_off;
        }
    }
    if (v->type && v->type->kind == ST_TYPE_FB) {
        ref->fbinfo = &ctx->pous[v->type->pou_index];
    }

    /* Postfix chain: .member and [index] */
    for (;;) {
        if (at_sym(ctx, "[")) {
            advance(ctx);
            if (ref->is_natfb || ref->is_io || ref->is_bit) {
                st_err(ctx, "Cannot subscript this variable");
                return -2;
            }
            if (type_is_string(ref->type)) {
                /* STRING character access: s[i] -> CHAR at addr + i */
                st_val_t idx = parse_expr_val(ctx);
                idx = coerce_val(ctx, idx, MPLC_TYPE_DINT);
                expect_sym(ctx, "]");
                ref_make_dynamic(ctx, ref);
                ref->dyn_addr = ir_expr_binop(IR_BIN_ADD, ref->dyn_addr,
                                              idx.expr, MPLC_TYPE_DINT);
                ref->type = type_elem(ctx, MPLC_TYPE_CHAR);
                continue;
            }
            ref_index(ctx, ref);
            continue;
        }
        if (at_sym(ctx, ".") ) {
            const st_token_t *mem;
            advance(ctx);
            mem = peek(ctx);
            if (mem->kind != ST_TOK_IDENT) {
                st_err(ctx, "Expected member name after '.'");
                return -2;
            }
            advance(ctx);
            if (ref->is_natfb) {
                /* handled by caller via ref state */
                int i;
                const st_natfb_desc_t *desc = ref->natfb;
                if (!desc) {
                    st_err(ctx, "Unknown function block type");
                    return -2;
                }
                for (i = 0; i < desc->output_count; i++) {
                    if (strcasecmp(mem->text, desc->outputs[i].name) == 0) {
                        /* materialized by caller through natfb_field below */
                        ref->bit = desc->outputs[i].field; /* reuse as field id */
                        ref->is_bit = false;
                        ref->type = type_elem(ctx, desc->outputs[i].type);
                        ref->is_natfb = false;
                        ref->base = NULL;
                        ref->is_io = false;
                        /* mark with special flag via fbinfo==NULL && natfb!=NULL */
                        return 1; /* native FB field reference */
                    }
                }
                st_err(ctx, "Unknown output '%s' on %s", mem->text, desc->name);
                return -2;
            }
            if (ref->fbinfo) {
                st_var_t *m = scope_find(&ref->fbinfo->scope, mem->text);
                if (!m) {
                    st_err(ctx, "No member '%s' in %s", mem->text, ref->fbinfo->name);
                    return -2;
                }
                if (m->native_fb >= 0) {
                    /* nested native FB: reference through its slot member */
                    ref->is_natfb = true;
                    ref->natfb = natfb_by_type((mplc_native_fb_t)m->native_fb);
                    if (ref->dyn_addr) {
                        ir_expr_t *slot_addr = ir_expr_binop(
                            IR_BIN_ADD, ref->dyn_addr,
                            ir_expr_literal_i32((int32_t)m->slot_member),
                            MPLC_TYPE_DINT);
                        ref->natfb_addr = ir_expr_load_ind(slot_addr, MPLC_TYPE_DINT);
                    } else if (ref->inst_rel) {
                        ref->natfb_addr = ir_expr_inst_var(
                            ref->static_off + m->slot_member, MPLC_TYPE_DINT);
                    } else {
                        ref->natfb_addr = ir_expr_var(
                            ref->static_off + m->slot_member, MPLC_TYPE_DINT);
                    }
                    ref->fbinfo = NULL;
                    ref->type = NULL;
                    continue;
                }
                if (ref->dyn_addr) {
                    ref->dyn_addr = ir_expr_binop(
                        IR_BIN_ADD, ref->dyn_addr,
                        ir_expr_literal_i32((int32_t)m->offset), MPLC_TYPE_DINT);
                } else {
                    ref->static_off += m->offset;
                }
                ref->type = m->type;
                ref->fbinfo = (m->type && m->type->kind == ST_TYPE_FB)
                                  ? &ctx->pous[m->type->pou_index] : NULL;
                continue;
            }
            if (ref->type && ref->type->kind == ST_TYPE_STRUCT) {
                uint32_t f;
                bool found = false;
                for (f = 0; f < ref->type->field_count; f++) {
                    if (strcasecmp(ref->type->fields[f].name, mem->text) == 0) {
                        if (ref->dyn_addr) {
                            ref->dyn_addr = ir_expr_binop(
                                IR_BIN_ADD, ref->dyn_addr,
                                ir_expr_literal_i32((int32_t)ref->type->fields[f].offset),
                                MPLC_TYPE_DINT);
                        } else {
                            ref->static_off += ref->type->fields[f].offset;
                        }
                        ref->type = ref->type->fields[f].type;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    st_err(ctx, "No field '%s' in structure", mem->text);
                    return -2;
                }
                if (ref->type && ref->type->kind == ST_TYPE_FB) {
                    ref->fbinfo = &ctx->pous[ref->type->pou_index];
                }
                continue;
            }
            st_err(ctx, "Member access on non-structured value");
            return -2;
        }
        break;
    }
    return 0;
}

/* Materialize a native FB field read (after ref_resolve returned 1). */
static st_val_t natfb_field_val(st_ctx_t *ctx, const st_ref_t *ref)
{
    mplc_type_t eff = type_effective(ref->type);
    uint8_t field = ref->bit;
    mplc_type_t read_type = (eff == MPLC_TYPE_BOOL) ? MPLC_TYPE_BOOL : MPLC_TYPE_DINT;
    ir_expr_t *e;
    st_val_t v;
    if (ref->natfb_addr) {
        e = ir_expr_fb_field(ref->natfb->fb, 0, field, read_type);
        e->left = ref->natfb_addr;
    } else {
        e = ir_expr_fb_field(ref->natfb->fb, ref->natfb_off, field, read_type);
    }
    if (eff == MPLC_TYPE_TIME) {
        e = ir_expr_conv(e, MPLC_TYPE_DINT, MPLC_TYPE_TIME);
    } else if (eff != MPLC_TYPE_BOOL && eff != MPLC_TYPE_DINT) {
        e = ir_expr_conv(e, MPLC_TYPE_DINT, eff);
    }
    v = val_expr(ctx, e, type_elem(ctx, eff));
    return v;
}

/* ------------------------------------------------------------------ */
/* Binary / unary operations                                           */
/* ------------------------------------------------------------------ */

static st_val_t make_compare(st_ctx_t *ctx, ir_binop_t op, st_val_t a, st_val_t b)
{
    mplc_type_t ta = type_effective(a.type);
    mplc_type_t tb = type_effective(b.type);
    st_type_t *bool_t = type_elem(ctx, MPLC_TYPE_BOOL);

    if (ta == MPLC_TYPE_STRING && tb == MPLC_TYPE_STRING) {
        ir_expr_t **args = (ir_expr_t **)calloc(2, sizeof(ir_expr_t *));
        ir_expr_t *cmp;
        if (!args) return val_none(ctx);
        args[0] = a.expr;
        args[1] = b.expr;
        cmp = ir_expr_native_fn(MPLC_FN_STR_CMP, args, 2, MPLC_TYPE_DINT);
        return val_expr(ctx, ir_expr_binop(op, cmp, ir_expr_literal_i32(0),
                                           MPLC_TYPE_BOOL), bool_t);
    }
    if (ta == MPLC_TYPE_BOOL || tb == MPLC_TYPE_BOOL) {
        if (ta != MPLC_TYPE_BOOL || tb != MPLC_TYPE_BOOL ||
            (op != IR_BIN_EQ && op != IR_BIN_NE)) {
            st_err(ctx, "Invalid BOOL comparison");
            return val_none(ctx);
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, MPLC_TYPE_BOOL),
                        bool_t);
    }
    if (type_is_datetime(ta) || type_is_datetime(tb)) {
        if (ta != tb) {
            st_err(ctx, "Cannot compare different date/time types");
            return val_none(ctx);
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, MPLC_TYPE_BOOL),
                        bool_t);
    }
    {
        mplc_type_t common = promote_numeric(ta, tb);
        a = coerce_val(ctx, a, common);
        b = coerce_val(ctx, b, common);
        if (a.is_const && b.is_const) {
            bool res = false;
            if (type_is_real(common)) {
                switch (op) {
                case IR_BIN_EQ: res = a.cr == b.cr; break;
                case IR_BIN_NE: res = a.cr != b.cr; break;
                case IR_BIN_LT: res = a.cr < b.cr; break;
                case IR_BIN_LE: res = a.cr <= b.cr; break;
                case IR_BIN_GT: res = a.cr > b.cr; break;
                default: res = a.cr >= b.cr; break;
                }
            } else {
                switch (op) {
                case IR_BIN_EQ: res = a.ci == b.ci; break;
                case IR_BIN_NE: res = a.ci != b.ci; break;
                case IR_BIN_LT: res = a.ci < b.ci; break;
                case IR_BIN_LE: res = a.ci <= b.ci; break;
                case IR_BIN_GT: res = a.ci > b.ci; break;
                default: res = a.ci >= b.ci; break;
                }
            }
            return val_const_int(ctx, res ? 1 : 0, MPLC_TYPE_BOOL);
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, MPLC_TYPE_BOOL),
                        bool_t);
    }
}

static st_val_t make_arith(st_ctx_t *ctx, ir_binop_t op, st_val_t a, st_val_t b)
{
    mplc_type_t ta = type_effective(a.type);
    mplc_type_t tb = type_effective(b.type);

    /* Date/time arithmetic (IEC table of ADD/SUB combinations) */
    if (type_is_datetime(ta) || type_is_datetime(tb)) {
        mplc_type_t result = MPLC_TYPE_TIME;
        if (op == IR_BIN_ADD) {
            if (ta == MPLC_TYPE_TIME && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_TIME;
            else if (ta == MPLC_TYPE_TOD && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_TOD;
            else if (ta == MPLC_TYPE_DT && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_DT;
            else if (ta == MPLC_TYPE_TIME && tb == MPLC_TYPE_TOD) result = MPLC_TYPE_TOD;
            else if (ta == MPLC_TYPE_TIME && tb == MPLC_TYPE_DT) result = MPLC_TYPE_DT;
            else {
                st_err(ctx, "Invalid date/time addition");
                return val_none(ctx);
            }
            if (a.is_const && b.is_const) {
                return val_const_int(ctx, a.ci + b.ci, result);
            }
            return val_expr(ctx, ir_expr_binop(IR_BIN_ADD, a.expr, b.expr, result),
                            type_elem(ctx, result));
        }
        if (op == IR_BIN_SUB) {
            if (ta == MPLC_TYPE_TIME && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_TIME;
            else if (ta == MPLC_TYPE_TOD && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_TOD;
            else if (ta == MPLC_TYPE_TOD && tb == MPLC_TYPE_TOD) result = MPLC_TYPE_TIME;
            else if (ta == MPLC_TYPE_DT && tb == MPLC_TYPE_TIME) result = MPLC_TYPE_DT;
            else if (ta == MPLC_TYPE_DT && tb == MPLC_TYPE_DT) result = MPLC_TYPE_TIME;
            else if (ta == MPLC_TYPE_DATE && tb == MPLC_TYPE_DATE) result = MPLC_TYPE_TIME;
            else {
                st_err(ctx, "Invalid date/time subtraction");
                return val_none(ctx);
            }
            if (a.is_const && b.is_const) {
                return val_const_int(ctx, a.ci - b.ci, result);
            }
            return val_expr(ctx, ir_expr_binop(IR_BIN_SUB, a.expr, b.expr, result),
                            type_elem(ctx, result));
        }
        if ((op == IR_BIN_MUL || op == IR_BIN_DIV) && ta == MPLC_TYPE_TIME) {
            if (type_is_real(tb)) {
                st_val_t t = coerce_val(ctx, a, MPLC_TYPE_TIME);
                ir_expr_t *as_r = ir_expr_conv(t.expr, MPLC_TYPE_TIME, MPLC_TYPE_LREAL);
                st_val_t f = coerce_val(ctx, b, MPLC_TYPE_LREAL);
                ir_expr_t *r = ir_expr_binop(op, as_r, f.expr, MPLC_TYPE_LREAL);
                return val_expr(ctx, ir_expr_conv(r, MPLC_TYPE_LREAL, MPLC_TYPE_TIME),
                                type_elem(ctx, MPLC_TYPE_TIME));
            }
            if (type_is_any_int(tb)) {
                st_val_t n = coerce_val(ctx, b, MPLC_TYPE_LINT);
                ir_expr_t *nn = n.expr;
                if (n.is_const) {
                    nn = ir_expr_literal_i64(n.ci, MPLC_TYPE_LINT);
                }
                if (a.is_const && n.is_const) {
                    return val_const_int(ctx, op == IR_BIN_MUL ? a.ci * n.ci
                                              : (n.ci != 0 ? a.ci / n.ci : 0),
                                         MPLC_TYPE_TIME);
                }
                return val_expr(ctx,
                                ir_expr_binop(op, a.expr, nn, MPLC_TYPE_TIME),
                                type_elem(ctx, MPLC_TYPE_TIME));
            }
        }
        st_err(ctx, "Invalid date/time arithmetic");
        return val_none(ctx);
    }

    if (!((type_is_any_int(ta) || type_is_real(ta)) &&
          (type_is_any_int(tb) || type_is_real(tb)))) {
        st_err(ctx, "Arithmetic requires numeric operands");
        return val_none(ctx);
    }
    {
        mplc_type_t common = promote_numeric(ta, tb);
        if (op == IR_BIN_MOD && type_is_real(common)) {
            st_err(ctx, "MOD requires integer operands");
            return val_none(ctx);
        }
        a = coerce_val(ctx, a, common);
        b = coerce_val(ctx, b, common);
        if (a.is_const && b.is_const) {
            if (type_is_real(common)) {
                double r = 0.0;
                switch (op) {
                case IR_BIN_ADD: r = a.cr + b.cr; break;
                case IR_BIN_SUB: r = a.cr - b.cr; break;
                case IR_BIN_MUL: r = a.cr * b.cr; break;
                case IR_BIN_DIV: r = b.cr != 0.0 ? a.cr / b.cr : 0.0; break;
                default: break;
                }
                return val_const_real(ctx, r, common);
            } else {
                int64_t r = 0;
                switch (op) {
                case IR_BIN_ADD: r = a.ci + b.ci; break;
                case IR_BIN_SUB: r = a.ci - b.ci; break;
                case IR_BIN_MUL: r = a.ci * b.ci; break;
                case IR_BIN_DIV: r = b.ci != 0 ? a.ci / b.ci : 0; break;
                case IR_BIN_MOD: r = b.ci != 0 ? a.ci % b.ci : 0; break;
                default: break;
                }
                return val_const_int(ctx, r, common);
            }
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, common),
                        type_elem(ctx, common));
    }
}

static st_val_t make_logic(st_ctx_t *ctx, ir_binop_t op, st_val_t a, st_val_t b)
{
    mplc_type_t ta = type_effective(a.type);
    mplc_type_t tb = type_effective(b.type);
    if (ta == MPLC_TYPE_BOOL && tb == MPLC_TYPE_BOOL) {
        if (a.is_const && b.is_const) {
            int64_t r = op == IR_BIN_AND ? (a.ci && b.ci)
                        : op == IR_BIN_OR ? (a.ci || b.ci)
                                          : ((a.ci != 0) ^ (b.ci != 0));
            return val_const_int(ctx, r, MPLC_TYPE_BOOL);
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, MPLC_TYPE_BOOL),
                        type_elem(ctx, MPLC_TYPE_BOOL));
    }
    if (type_is_any_int(ta) && type_is_any_int(tb)) {
        mplc_type_t common = promote_numeric(ta, tb);
        a = coerce_val(ctx, a, common);
        b = coerce_val(ctx, b, common);
        if (a.is_const && b.is_const) {
            int64_t r = op == IR_BIN_AND ? (a.ci & b.ci)
                        : op == IR_BIN_OR ? (a.ci | b.ci)
                                          : (a.ci ^ b.ci);
            return val_const_int(ctx, r, common);
        }
        return val_expr(ctx, ir_expr_binop(op, a.expr, b.expr, common),
                        type_elem(ctx, common));
    }
    st_err(ctx, "AND/OR/XOR require BOOL or bit-string operands");
    return val_none(ctx);
}

static st_val_t make_neg(st_ctx_t *ctx, st_val_t a)
{
    mplc_type_t ta = type_effective(a.type);
    if (a.is_const) {
        if (type_is_real(ta)) return val_const_real(ctx, -a.cr, ta);
        if (ta == MPLC_TYPE_TIME) return val_const_int(ctx, -a.ci, ta);
        {
            mplc_type_t rt = mplc_type_is_signed(ta) ? ta
                              : signed_of_bits(mplc_type_bits(ta) * 2U);
            return val_const_int(ctx, -a.ci, rt);
        }
    }
    if (type_is_real(ta) || ta == MPLC_TYPE_TIME) {
        return val_expr(ctx, ir_expr_unop(IR_UN_NEG, a.expr, ta),
                        type_elem(ctx, ta));
    }
    if (type_is_any_int(ta)) {
        mplc_type_t rt = mplc_type_is_signed(ta) ? ta
                          : signed_of_bits(mplc_type_bits(ta) * 2U);
        a = coerce_val(ctx, a, rt);
        return val_expr(ctx, ir_expr_unop(IR_UN_NEG, a.expr, rt),
                        type_elem(ctx, rt));
    }
    st_err(ctx, "Unary minus requires a numeric operand");
    return val_none(ctx);
}

static st_val_t make_not(st_ctx_t *ctx, st_val_t a)
{
    mplc_type_t ta = type_effective(a.type);
    if (ta == MPLC_TYPE_BOOL) {
        if (a.is_const) return val_const_int(ctx, a.ci ? 0 : 1, MPLC_TYPE_BOOL);
        return val_expr(ctx, ir_expr_unop(IR_UN_NOT, a.expr, MPLC_TYPE_BOOL),
                        type_elem(ctx, MPLC_TYPE_BOOL));
    }
    if (type_is_any_int(ta)) {
        if (a.is_const) {
            uint64_t mask = mplc_type_bits(ta) >= 64U
                                ? ~0ULL : ((1ULL << mplc_type_bits(ta)) - 1ULL);
            return val_const_int(ctx, (int64_t)(~(uint64_t)a.ci & mask), ta);
        }
        return val_expr(ctx, ir_expr_unop(IR_UN_NOT, a.expr, ta),
                        type_elem(ctx, ta));
    }
    st_err(ctx, "NOT requires BOOL or bit-string operand");
    return val_none(ctx);
}

static st_val_t make_expt(st_ctx_t *ctx, st_val_t a, st_val_t b)
{
    ir_expr_t **args;
    a = coerce_val(ctx, a, MPLC_TYPE_LREAL);
    b = coerce_val(ctx, b, MPLC_TYPE_LREAL);
    args = (ir_expr_t **)calloc(2, sizeof(ir_expr_t *));
    if (!args) return val_none(ctx);
    args[0] = a.expr;
    args[1] = b.expr;
    return val_expr(ctx, ir_expr_native_fn(MPLC_FN_EXPT, args, 2, MPLC_TYPE_LREAL),
                    type_elem(ctx, MPLC_TYPE_LREAL));
}

/* ------------------------------------------------------------------ */
/* Expression grammar (IEC 61131-3 precedence, Table 71)               */
/* ------------------------------------------------------------------ */

static st_val_t parse_primary_val(st_ctx_t *ctx);

static st_val_t parse_power(st_ctx_t *ctx)
{
    st_val_t left = parse_primary_val(ctx);
    while (at_sym(ctx, "**")) {
        st_val_t right;
        advance(ctx);
        right = parse_primary_val(ctx);
        left = make_expt(ctx, left, right);
    }
    return left;
}

static st_val_t parse_unary_val(st_ctx_t *ctx)
{
    if (at_sym(ctx, "-")) {
        advance(ctx);
        return make_neg(ctx, parse_unary_val(ctx));
    }
    if (at_sym(ctx, "+")) {
        advance(ctx);
        return parse_unary_val(ctx);
    }
    if (at_kw(ctx, "NOT")) {
        advance(ctx);
        return make_not(ctx, parse_unary_val(ctx));
    }
    return parse_power(ctx);
}

static st_val_t parse_mul_val(st_ctx_t *ctx)
{
    st_val_t left = parse_unary_val(ctx);
    for (;;) {
        if (at_sym(ctx, "*")) {
            advance(ctx);
            left = make_arith(ctx, IR_BIN_MUL, left, parse_unary_val(ctx));
        } else if (at_sym(ctx, "/")) {
            advance(ctx);
            left = make_arith(ctx, IR_BIN_DIV, left, parse_unary_val(ctx));
        } else if (at_kw(ctx, "MOD")) {
            advance(ctx);
            left = make_arith(ctx, IR_BIN_MOD, left, parse_unary_val(ctx));
        } else {
            break;
        }
    }
    return left;
}

static st_val_t parse_add_val(st_ctx_t *ctx)
{
    st_val_t left = parse_mul_val(ctx);
    for (;;) {
        if (at_sym(ctx, "+")) {
            advance(ctx);
            left = make_arith(ctx, IR_BIN_ADD, left, parse_mul_val(ctx));
        } else if (at_sym(ctx, "-")) {
            advance(ctx);
            left = make_arith(ctx, IR_BIN_SUB, left, parse_mul_val(ctx));
        } else {
            break;
        }
    }
    return left;
}

static st_val_t parse_relational(st_ctx_t *ctx)
{
    st_val_t left = parse_add_val(ctx);
    for (;;) {
        ir_binop_t op;
        if (at_sym(ctx, "<=")) op = IR_BIN_LE;
        else if (at_sym(ctx, ">=")) op = IR_BIN_GE;
        else if (at_sym(ctx, "<")) op = IR_BIN_LT;
        else if (at_sym(ctx, ">")) op = IR_BIN_GT;
        else break;
        advance(ctx);
        left = make_compare(ctx, op, left, parse_add_val(ctx));
    }
    return left;
}

static st_val_t parse_equality(st_ctx_t *ctx)
{
    st_val_t left = parse_relational(ctx);
    for (;;) {
        ir_binop_t op;
        if (at_sym(ctx, "=")) op = IR_BIN_EQ;
        else if (at_sym(ctx, "<>")) op = IR_BIN_NE;
        else break;
        advance(ctx);
        left = make_compare(ctx, op, left, parse_relational(ctx));
    }
    return left;
}

static st_val_t parse_and_val(st_ctx_t *ctx)
{
    st_val_t left = parse_equality(ctx);
    while (at_kw(ctx, "AND") || at_sym(ctx, "&")) {
        advance(ctx);
        left = make_logic(ctx, IR_BIN_AND, left, parse_equality(ctx));
    }
    return left;
}

static st_val_t parse_xor_val(st_ctx_t *ctx)
{
    st_val_t left = parse_and_val(ctx);
    while (at_kw(ctx, "XOR")) {
        advance(ctx);
        left = make_logic(ctx, IR_BIN_XOR, left, parse_and_val(ctx));
    }
    return left;
}

static st_val_t parse_expr_val(st_ctx_t *ctx)
{
    st_val_t left = parse_xor_val(ctx);
    while (at_kw(ctx, "OR")) {
        advance(ctx);
        left = make_logic(ctx, IR_BIN_OR, left, parse_xor_val(ctx));
    }
    return left;
}

/* ------------------------------------------------------------------ */
/* Assignment construction (handles strings and aggregates)            */
/* ------------------------------------------------------------------ */

static int make_assign(st_ctx_t *ctx, st_val_t dst, st_val_t src, ir_stmt_t *out)
{
    memset(out, 0, sizeof(*out));

    if (type_is_string(dst.type)) {
        ir_expr_t **args;
        if (!type_is_string(src.type)) {
            st_err(ctx, "Cannot assign non-string to STRING");
            return -1;
        }
        args = (ir_expr_t **)calloc(3, sizeof(ir_expr_t *));
        if (!args) return -1;
        args[0] = dst.expr;
        args[1] = ir_expr_literal_i32((int32_t)dst.type->str_cap);
        args[2] = src.expr;
        out->kind = IR_STMT_EXPR;
        out->u.expr = ir_expr_native_fn(MPLC_FN_STR_COPY, args, 3, MPLC_TYPE_STRING);
        return 0;
    }

    if (dst.aggregate || src.aggregate) {
        ir_expr_t **args;
        if (!dst.aggregate || !src.aggregate ||
            !dst.type || !src.type || dst.type->size != src.type->size) {
            st_err(ctx, "Incompatible aggregate assignment");
            return -1;
        }
        args = (ir_expr_t **)calloc(3, sizeof(ir_expr_t *));
        if (!args) return -1;
        args[0] = dst.expr;
        args[1] = src.expr;
        args[2] = ir_expr_literal_i32((int32_t)dst.type->size);
        out->kind = IR_STMT_EXPR;
        out->u.expr = ir_expr_native_fn(MPLC_FN_MEM_COPY, args, 3, MPLC_TYPE_DINT);
        return 0;
    }

    if (!dst.lvalue) {
        st_err(ctx, "Assignment target is not assignable");
        return -1;
    }

    /* CHAR := single-char STRING */
    if (type_effective(dst.type) == MPLC_TYPE_CHAR && type_is_string(src.type)) {
        ir_expr_t *addr = ir_expr_binop(IR_BIN_ADD, src.expr,
                                        ir_expr_literal_i32(1), MPLC_TYPE_DINT);
        src = val_expr(ctx, ir_expr_load_ind(addr, MPLC_TYPE_CHAR),
                       type_elem(ctx, MPLC_TYPE_CHAR));
    }

    src = coerce_val(ctx, src, type_effective(dst.type));
    out->kind = IR_STMT_ASSIGN;
    out->u.assign.target = dst.expr;
    out->u.assign.value = src.expr;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Call argument collection                                            */
/* ------------------------------------------------------------------ */

#define ST_MAX_CALL_ARGS 16

typedef struct {
    char     name[64];   /* empty = positional */
    bool     is_output;  /* name => lvalue */
    bool     negated;    /* NOT name => lvalue */
    st_val_t in_val;     /* input expression */
    st_val_t out_lv;     /* output target lvalue */
    uint32_t line;
} st_call_arg_t;

/* Parse '(' already consumed; reads args until ')'. */
static int parse_call_args(st_ctx_t *ctx, st_call_arg_t *args, int *out_count)
{
    int count = 0;
    *out_count = 0;
    if (accept_sym(ctx, ")")) {
        return 0;
    }
    for (;;) {
        st_call_arg_t *arg;
        if (count >= ST_MAX_CALL_ARGS) {
            st_err(ctx, "Too many call arguments");
            return -1;
        }
        arg = &args[count];
        memset(arg, 0, sizeof(*arg));
        arg->line = cur_line(ctx);

        if (peek(ctx)->kind == ST_TOK_IDENT && !is_keyword(peek(ctx)->text) &&
            (peek_n(ctx, 1)->kind == ST_TOK_SYMBOL &&
             (strcmp(peek_n(ctx, 1)->text, ":=") == 0 ||
              strcmp(peek_n(ctx, 1)->text, "=>") == 0))) {
            strncpy(arg->name, peek(ctx)->text, sizeof(arg->name) - 1U);
            advance(ctx);
            if (accept_sym(ctx, "=>")) {
                st_ref_t ref;
                const st_token_t *t = peek(ctx);
                arg->is_output = true;
                if (t->kind != ST_TOK_IDENT) {
                    st_err(ctx, "Expected variable after '=>'");
                    return -1;
                }
                advance(ctx);
                {
                    int rr = ref_resolve(ctx, t->text, &ref);
                    if (rr < 0) {
                        st_err(ctx, "Unknown variable '%s'", t->text);
                        return -1;
                    }
                    if (rr == 1) {
                        st_err(ctx, "Output target must be assignable");
                        return -1;
                    }
                    arg->out_lv = ref_materialize(ctx, &ref);
                }
            } else {
                expect_sym(ctx, ":=");
                arg->in_val = parse_expr_val(ctx);
            }
        } else {
            arg->in_val = parse_expr_val(ctx);
        }
        count++;
        if (accept_sym(ctx, ",")) {
            continue;
        }
        break;
    }
    if (!expect_sym(ctx, ")")) {
        return -1;
    }
    *out_count = count;
    return 0;
}

/* ------------------------------------------------------------------ */
/* User function calls                                                 */
/* ------------------------------------------------------------------ */

static st_val_t make_var_val(st_ctx_t *ctx, const st_var_t *v, bool inst_rel_ok)
{
    st_ref_t ref;
    memset(&ref, 0, sizeof(ref));
    ref.base = (st_var_t *)v;
    ref.type = v->type;
    ref.static_off = v->offset;
    ref.inst_rel = v->inst_rel && inst_rel_ok;
    ref.is_io = v->dir != MPLC_IO_MEM;
    ref.is_bit = v->is_bit;
    ref.bit = v->bit;
    return ref_materialize(ctx, &ref);
}

static st_val_t parse_function_call(st_ctx_t *ctx, st_pou_info_t *fn)
{
    st_call_arg_t args[ST_MAX_CALL_ARGS];
    int argc = 0;
    ir_stmt_t *arg_stores = NULL;
    uint32_t arg_store_count = 0;
    ir_stmt_t *out_stores = NULL;
    uint32_t out_store_count = 0;
    int i;
    int positional_idx = 0;
    ir_expr_t *result = NULL;
    st_val_t rv;

    if (parse_call_args(ctx, args, &argc) != 0) {
        return val_none(ctx);
    }

    for (i = 0; i < argc; i++) {
        st_call_arg_t *a = &args[i];
        st_var_t *param = NULL;

        if (a->name[0] != '\0') {
            if (strcasecmp(a->name, "EN") == 0 || strcasecmp(a->name, "ENO") == 0) {
                st_err(ctx, "EN/ENO are only supported in call statements");
                return val_none(ctx);
            }
            param = scope_find(&fn->scope, a->name);
            if (!param || (param->vclass != ST_VC_INPUT &&
                           param->vclass != ST_VC_OUTPUT &&
                           param->vclass != ST_VC_INOUT)) {
                st_err(ctx, "No parameter '%s' on %s", a->name, fn->name);
                return val_none(ctx);
            }
        } else {
            /* positional: next INPUT parameter */
            uint32_t k;
            int seen = 0;
            for (k = 0; k < fn->scope.count; k++) {
                if (fn->scope.vars[k].vclass == ST_VC_INPUT) {
                    if (seen == positional_idx) {
                        param = &fn->scope.vars[k];
                        break;
                    }
                    seen++;
                }
            }
            positional_idx++;
            if (!param) {
                st_err(ctx, "Too many positional arguments for %s", fn->name);
                return val_none(ctx);
            }
        }

        if (a->is_output || param->vclass == ST_VC_OUTPUT) {
            ir_stmt_t st;
            st_val_t pv;
            if (!a->is_output) {
                st_err(ctx, "Output parameter '%s' requires '=>'", param->name);
                return val_none(ctx);
            }
            pv = make_var_val(ctx, param, false);
            if (make_assign(ctx, a->out_lv, pv, &st) != 0) {
                return val_none(ctx);
            }
            append_stmt(&out_stores, &out_store_count, &st);
        } else {
            /* copy-in (through a temp for nested-call safety) */
            ir_stmt_t st;
            st_val_t dst = make_var_val(ctx, param, false);
            mplc_type_t eff = type_effective(param->type);
            if (type_is_scalar(param->type) && eff != MPLC_TYPE_STRING) {
                uint32_t tmp_off = alloc_temp(ctx, eff);
                st_val_t tmp_lv;
                st_val_t tmp_rv;
                ir_expr_t *tmp_expr = ir_expr_var(tmp_off, eff);
                tmp_lv = val_expr(ctx, tmp_expr, type_elem(ctx, eff));
                tmp_lv.lvalue = true;
                if (make_assign(ctx, tmp_lv, a->in_val, &st) != 0) {
                    return val_none(ctx);
                }
                append_stmt(&arg_stores, &arg_store_count, &st);
                tmp_rv = val_expr(ctx, ir_expr_var(tmp_off, eff), type_elem(ctx, eff));
                if (make_assign(ctx, dst, tmp_rv, &st) != 0) {
                    return val_none(ctx);
                }
                append_stmt(&arg_stores, &arg_store_count, &st);
            } else {
                if (make_assign(ctx, dst, a->in_val, &st) != 0) {
                    return val_none(ctx);
                }
                append_stmt(&arg_stores, &arg_store_count, &st);
            }
            if (param->vclass == ST_VC_INOUT) {
                ir_stmt_t stout;
                st_val_t pv = make_var_val(ctx, param, false);
                if (!a->in_val.lvalue && !a->in_val.aggregate) {
                    st_err(ctx, "VAR_IN_OUT argument must be a variable");
                    return val_none(ctx);
                }
                if (make_assign(ctx, a->in_val, pv, &stout) != 0) {
                    return val_none(ctx);
                }
                append_stmt(&out_stores, &out_store_count, &stout);
            }
        }
    }

    if (fn->return_type) {
        mplc_type_t eff = type_effective(fn->return_type);
        result = ir_expr_var(fn->result_offset, eff);
        if (eff == MPLC_TYPE_STRING) {
            result->str_cap = fn->return_type->str_cap;
        }
    }

    rv = val_expr(ctx,
                  ir_expr_call(fn->pou_id, false, NULL,
                               arg_stores, arg_store_count,
                               out_stores, out_store_count,
                               result,
                               fn->return_type ? type_effective(fn->return_type)
                                               : MPLC_TYPE_BOOL),
                  fn->return_type ? fn->return_type : type_elem(ctx, MPLC_TYPE_BOOL));
    return rv;
}

/* ------------------------------------------------------------------ */
/* Standard function library                                           */
/* ------------------------------------------------------------------ */

static ir_expr_t **arg_array(st_ctx_t *ctx, int n)
{
    ir_expr_t **a = (ir_expr_t **)calloc((size_t)n, sizeof(ir_expr_t *));
    if (!a) {
        st_err(ctx, "Out of memory");
    }
    return a;
}

static st_val_t temp_string_val(st_ctx_t *ctx)
{
    uint32_t off = alloc_temp_string(ctx);
    st_val_t v;
    memset(&v, 0, sizeof(v));
    v.expr = ir_expr_literal_str(off, ST_TEMP_STR_CAP);
    v.type = type_string_cap(ctx, ST_TEMP_STR_CAP);
    return v;
}

static bool check_string_arg(st_ctx_t *ctx, const st_val_t *v)
{
    if (!type_is_string(v->type)) {
        st_err(ctx, "Expected STRING argument");
        return false;
    }
    return true;
}

static st_val_t std_math1(st_ctx_t *ctx, uint16_t fn, st_val_t a)
{
    ir_expr_t **args = arg_array(ctx, 1);
    if (!args) return val_none(ctx);
    a = coerce_val(ctx, a, MPLC_TYPE_LREAL);
    args[0] = a.expr;
    return val_expr(ctx, ir_expr_native_fn(fn, args, 1, MPLC_TYPE_LREAL),
                    type_elem(ctx, MPLC_TYPE_LREAL));
}

static uint16_t sel_fn_by_type(mplc_type_t t, uint16_t fi32, uint16_t fu32,
                               uint16_t fi64, uint16_t fu64, uint16_t fr64)
{
    switch (mplc_type_class(t)) {
    case MPLC_CLASS_R64:
        return fr64;
    case MPLC_CLASS_I64:
        return mplc_type_is_signed(t) ? fi64 : fu64;
    default:
        return mplc_type_is_signed(t) ? fi32 : fu32;
    }
}

/* Attempt to handle a standard-function call; '(' consumed next is args.
 * Returns true if the name was recognized. */
static bool parse_std_function(st_ctx_t *ctx, const char *name, st_val_t *out)
{
    st_call_arg_t args[ST_MAX_CALL_ARGS];
    int argc = 0;
    int i;

    /* Type conversions: <SRC>_TO_<DST> */
    {
        const char *sep = NULL;
        const char *p;
        for (p = name; *p; p++) {
            if (strncasecmp(p, "_TO_", 4) == 0) {
                sep = p;
                break;
            }
        }
        if (sep) {
            char srcname[32], dstname[32];
            mplc_type_t src_t, dst_t;
            size_t sl = (size_t)(sep - name);
            if (sl < sizeof(srcname)) {
                memcpy(srcname, name, sl);
                srcname[sl] = '\0';
                strncpy(dstname, sep + 4, sizeof(dstname) - 1U);
                dstname[sizeof(dstname) - 1U] = '\0';
                if (elem_name_lookup(srcname, &src_t) &&
                    elem_name_lookup(dstname, &dst_t)) {
                    if (parse_call_args(ctx, args, &argc) != 0 || argc != 1) {
                        st_err(ctx, "%s expects 1 argument", name);
                        *out = val_none(ctx);
                        return true;
                    }
                    *out = convert_explicit(
                        ctx, coerce_val(ctx, args[0].in_val, src_t), dst_t);
                    return true;
                }
            }
        }
    }

    if (strcasecmp(name, "TRUNC") == 0) {
        ir_expr_t **a;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 1) {
            st_err(ctx, "TRUNC expects 1 argument");
            *out = val_none(ctx);
            return true;
        }
        a = arg_array(ctx, 1);
        if (!a) { *out = val_none(ctx); return true; }
        a[0] = coerce_val(ctx, args[0].in_val, MPLC_TYPE_LREAL).expr;
        *out = val_expr(ctx, ir_expr_native_fn(MPLC_FN_TRUNC_I32, a, 1, MPLC_TYPE_DINT),
                        type_elem(ctx, MPLC_TYPE_DINT));
        return true;
    }

    /* Single-argument LREAL math */
    {
        static const struct { const char *n; uint16_t fn; } math1[] = {
            { "SQRT", MPLC_FN_SQRT }, { "LN", MPLC_FN_LN },
            { "LOG", MPLC_FN_LOG }, { "EXP", MPLC_FN_EXP },
            { "SIN", MPLC_FN_SIN }, { "COS", MPLC_FN_COS },
            { "TAN", MPLC_FN_TAN }, { "ASIN", MPLC_FN_ASIN },
            { "ACOS", MPLC_FN_ACOS }, { "ATAN", MPLC_FN_ATAN }
        };
        size_t m;
        for (m = 0; m < sizeof(math1) / sizeof(math1[0]); m++) {
            if (strcasecmp(name, math1[m].n) == 0) {
                if (parse_call_args(ctx, args, &argc) != 0 || argc != 1) {
                    st_err(ctx, "%s expects 1 argument", name);
                    *out = val_none(ctx);
                    return true;
                }
                *out = std_math1(ctx, math1[m].fn, args[0].in_val);
                return true;
            }
        }
    }

    if (strcasecmp(name, "ATAN2") == 0 || strcasecmp(name, "EXPT") == 0) {
        bool is_expt = (name[0] == 'E' || name[0] == 'e');
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 2) {
            st_err(ctx, "%s expects 2 arguments", name);
            *out = val_none(ctx);
            return true;
        }
        if (is_expt) {
            *out = make_expt(ctx, args[0].in_val, args[1].in_val);
        } else {
            ir_expr_t **a = arg_array(ctx, 2);
            if (!a) { *out = val_none(ctx); return true; }
            a[0] = coerce_val(ctx, args[0].in_val, MPLC_TYPE_LREAL).expr;
            a[1] = coerce_val(ctx, args[1].in_val, MPLC_TYPE_LREAL).expr;
            *out = val_expr(ctx,
                            ir_expr_native_fn(MPLC_FN_ATAN2, a, 2, MPLC_TYPE_LREAL),
                            type_elem(ctx, MPLC_TYPE_LREAL));
        }
        return true;
    }

    if (strcasecmp(name, "ABS") == 0) {
        mplc_type_t t;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 1) {
            st_err(ctx, "ABS expects 1 argument");
            *out = val_none(ctx);
            return true;
        }
        t = type_effective(args[0].in_val.type);
        if (type_is_real(t)) {
            ir_expr_t **a = arg_array(ctx, 1);
            st_val_t v = coerce_val(ctx, args[0].in_val, MPLC_TYPE_LREAL);
            if (!a) { *out = val_none(ctx); return true; }
            a[0] = v.expr;
            v = val_expr(ctx, ir_expr_native_fn(MPLC_FN_ABS_R64, a, 1, MPLC_TYPE_LREAL),
                         type_elem(ctx, MPLC_TYPE_LREAL));
            if (t == MPLC_TYPE_REAL) {
                v = coerce_val(ctx, v, MPLC_TYPE_REAL);
            }
            *out = v;
        } else if (!mplc_type_is_signed(t)) {
            *out = args[0].in_val;
        } else {
            ir_expr_t **a = arg_array(ctx, 1);
            bool wide = mplc_type_class(t) == MPLC_CLASS_I64;
            if (!a) { *out = val_none(ctx); return true; }
            a[0] = args[0].in_val.expr;
            *out = val_expr(ctx,
                            ir_expr_native_fn(wide ? MPLC_FN_ABS_I64 : MPLC_FN_ABS_I32,
                                              a, 1, t),
                            type_elem(ctx, t));
        }
        return true;
    }

    if (strcasecmp(name, "MIN") == 0 || strcasecmp(name, "MAX") == 0) {
        bool is_min = (name[1] == 'I' || name[1] == 'i');
        mplc_type_t common;
        st_val_t acc;
        if (parse_call_args(ctx, args, &argc) != 0 || argc < 2) {
            st_err(ctx, "%s expects at least 2 arguments", name);
            *out = val_none(ctx);
            return true;
        }
        common = type_effective(args[0].in_val.type);
        for (i = 1; i < argc; i++) {
            common = promote_numeric(common, type_effective(args[i].in_val.type));
        }
        acc = coerce_val(ctx, args[0].in_val, common);
        for (i = 1; i < argc; i++) {
            ir_expr_t **a = arg_array(ctx, 2);
            st_val_t b = coerce_val(ctx, args[i].in_val, common);
            uint16_t fn = sel_fn_by_type(common,
                is_min ? MPLC_FN_MIN_I32 : MPLC_FN_MAX_I32,
                is_min ? MPLC_FN_MIN_U32 : MPLC_FN_MAX_U32,
                is_min ? MPLC_FN_MIN_I64 : MPLC_FN_MAX_I64,
                is_min ? MPLC_FN_MIN_U64 : MPLC_FN_MAX_U64,
                is_min ? MPLC_FN_MIN_R64 : MPLC_FN_MAX_R64);
            if (!a) { *out = val_none(ctx); return true; }
            a[0] = acc.expr;
            a[1] = b.expr;
            acc = val_expr(ctx, ir_expr_native_fn(fn, a, 2, common),
                           type_elem(ctx, common));
        }
        *out = acc;
        return true;
    }

    if (strcasecmp(name, "LIMIT") == 0) {
        mplc_type_t common;
        ir_expr_t **a;
        uint16_t fn;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 3) {
            st_err(ctx, "LIMIT expects (MN, IN, MX)");
            *out = val_none(ctx);
            return true;
        }
        common = promote_numeric(
            promote_numeric(type_effective(args[0].in_val.type),
                            type_effective(args[1].in_val.type)),
            type_effective(args[2].in_val.type));
        a = arg_array(ctx, 3);
        if (!a) { *out = val_none(ctx); return true; }
        a[0] = coerce_val(ctx, args[0].in_val, common).expr;
        a[1] = coerce_val(ctx, args[1].in_val, common).expr;
        a[2] = coerce_val(ctx, args[2].in_val, common).expr;
        fn = sel_fn_by_type(common, MPLC_FN_LIMIT_I32, MPLC_FN_LIMIT_U32,
                            MPLC_FN_LIMIT_I64, MPLC_FN_LIMIT_U64, MPLC_FN_LIMIT_R64);
        *out = val_expr(ctx, ir_expr_native_fn(fn, a, 3, common),
                        type_elem(ctx, common));
        return true;
    }

    if (strcasecmp(name, "SEL") == 0) {
        mplc_type_t common;
        st_val_t g, va, vb;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 3) {
            st_err(ctx, "SEL expects (G, IN0, IN1)");
            *out = val_none(ctx);
            return true;
        }
        g = coerce_val(ctx, args[0].in_val, MPLC_TYPE_BOOL);
        common = promote_numeric(type_effective(args[1].in_val.type),
                                 type_effective(args[2].in_val.type));
        va = coerce_val(ctx, args[1].in_val, common);
        vb = coerce_val(ctx, args[2].in_val, common);
        *out = val_expr(ctx, ir_expr_select(g.expr, va.expr, vb.expr, common),
                        type_elem(ctx, common));
        return true;
    }

    if (strcasecmp(name, "MUX") == 0) {
        mplc_type_t common;
        st_val_t k, acc;
        if (parse_call_args(ctx, args, &argc) != 0 || argc < 3) {
            st_err(ctx, "MUX expects (K, IN0, ..., INn)");
            *out = val_none(ctx);
            return true;
        }
        k = coerce_val(ctx, args[0].in_val, MPLC_TYPE_DINT);
        common = type_effective(args[1].in_val.type);
        for (i = 2; i < argc; i++) {
            common = promote_numeric(common, type_effective(args[i].in_val.type));
        }
        acc = coerce_val(ctx, args[argc - 1].in_val, common);
        for (i = argc - 2; i >= 1; i--) {
            st_val_t vin = coerce_val(ctx, args[i].in_val, common);
            ir_expr_t *cond = ir_expr_binop(IR_BIN_EQ, k.expr,
                                            ir_expr_literal_i32(i - 1),
                                            MPLC_TYPE_BOOL);
            acc = val_expr(ctx, ir_expr_select(cond, acc.expr, vin.expr, common),
                           type_elem(ctx, common));
        }
        *out = acc;
        return true;
    }

    if (strcasecmp(name, "SHL") == 0 || strcasecmp(name, "SHR") == 0 ||
        strcasecmp(name, "ROL") == 0 || strcasecmp(name, "ROR") == 0) {
        ir_binop_t op = strcasecmp(name, "SHL") == 0 ? IR_BIN_SHL
                        : strcasecmp(name, "SHR") == 0 ? IR_BIN_SHR
                        : strcasecmp(name, "ROL") == 0 ? IR_BIN_ROL : IR_BIN_ROR;
        mplc_type_t t;
        st_val_t vin, n;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 2) {
            st_err(ctx, "%s expects (IN, N)", name);
            *out = val_none(ctx);
            return true;
        }
        vin = args[0].in_val;
        t = type_effective(vin.type);
        if (!type_is_any_int(t)) {
            st_err(ctx, "%s requires an integer/bit-string input", name);
            *out = val_none(ctx);
            return true;
        }
        n = coerce_val(ctx, args[1].in_val,
                       mplc_type_bits(t) > 32U ? MPLC_TYPE_LINT : MPLC_TYPE_DINT);
        *out = val_expr(ctx, ir_expr_binop(op, vin.expr, n.expr, t),
                        type_elem(ctx, t));
        return true;
    }

    /* Extensible arithmetic / comparison as functions */
    if (strcasecmp(name, "ADD") == 0 || strcasecmp(name, "MUL") == 0) {
        ir_binop_t op = (name[0] == 'A' || name[0] == 'a') ? IR_BIN_ADD : IR_BIN_MUL;
        st_val_t acc;
        if (parse_call_args(ctx, args, &argc) != 0 || argc < 2) {
            st_err(ctx, "%s expects at least 2 arguments", name);
            *out = val_none(ctx);
            return true;
        }
        acc = args[0].in_val;
        for (i = 1; i < argc; i++) {
            acc = make_arith(ctx, op, acc, args[i].in_val);
        }
        *out = acc;
        return true;
    }
    if (strcasecmp(name, "SUB") == 0 || strcasecmp(name, "DIV") == 0 ||
        strcasecmp(name, "MOD") == 0) {
        ir_binop_t op = strcasecmp(name, "SUB") == 0 ? IR_BIN_SUB
                        : strcasecmp(name, "DIV") == 0 ? IR_BIN_DIV : IR_BIN_MOD;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 2) {
            st_err(ctx, "%s expects 2 arguments", name);
            *out = val_none(ctx);
            return true;
        }
        *out = make_arith(ctx, op, args[0].in_val, args[1].in_val);
        return true;
    }
    if (strcasecmp(name, "MOVE") == 0) {
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 1) {
            st_err(ctx, "MOVE expects 1 argument");
            *out = val_none(ctx);
            return true;
        }
        *out = args[0].in_val;
        return true;
    }
    {
        static const struct { const char *n; ir_binop_t op; } cmps[] = {
            { "GT", IR_BIN_GT }, { "GE", IR_BIN_GE }, { "EQ", IR_BIN_EQ },
            { "LE", IR_BIN_LE }, { "LT", IR_BIN_LT }, { "NE", IR_BIN_NE }
        };
        size_t m;
        for (m = 0; m < sizeof(cmps) / sizeof(cmps[0]); m++) {
            if (strcasecmp(name, cmps[m].n) == 0) {
                if (parse_call_args(ctx, args, &argc) != 0 || argc != 2) {
                    st_err(ctx, "%s expects 2 arguments", name);
                    *out = val_none(ctx);
                    return true;
                }
                *out = make_compare(ctx, cmps[m].op, args[0].in_val, args[1].in_val);
                return true;
            }
        }
    }

    /* String functions */
    if (strcasecmp(name, "LEN") == 0) {
        ir_expr_t **a;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 1 ||
            !check_string_arg(ctx, &args[0].in_val)) {
            *out = val_none(ctx);
            return true;
        }
        a = arg_array(ctx, 1);
        if (!a) { *out = val_none(ctx); return true; }
        a[0] = args[0].in_val.expr;
        *out = val_expr(ctx, ir_expr_native_fn(MPLC_FN_STR_LEN, a, 1, MPLC_TYPE_DINT),
                        type_elem(ctx, MPLC_TYPE_DINT));
        return true;
    }
    if (strcasecmp(name, "FIND") == 0) {
        ir_expr_t **a;
        if (parse_call_args(ctx, args, &argc) != 0 || argc != 2 ||
            !check_string_arg(ctx, &args[0].in_val) ||
            !check_string_arg(ctx, &args[1].in_val)) {
            *out = val_none(ctx);
            return true;
        }
        a = arg_array(ctx, 2);
        if (!a) { *out = val_none(ctx); return true; }
        a[0] = args[0].in_val.expr;
        a[1] = args[1].in_val.expr;
        *out = val_expr(ctx, ir_expr_native_fn(MPLC_FN_STR_FIND, a, 2, MPLC_TYPE_DINT),
                        type_elem(ctx, MPLC_TYPE_DINT));
        return true;
    }
    if (strcasecmp(name, "CONCAT") == 0) {
        st_val_t dst;
        st_val_t acc;
        if (parse_call_args(ctx, args, &argc) != 0 || argc < 2) {
            st_err(ctx, "CONCAT expects at least 2 arguments");
            *out = val_none(ctx);
            return true;
        }
        for (i = 0; i < argc; i++) {
            if (!check_string_arg(ctx, &args[i].in_val)) {
                *out = val_none(ctx);
                return true;
            }
        }
        dst = temp_string_val(ctx);
        acc = args[0].in_val;
        for (i = 1; i < argc; i++) {
            ir_expr_t **a = arg_array(ctx, 4);
            if (!a) { *out = val_none(ctx); return true; }
            a[0] = dst.expr;
            a[1] = ir_expr_literal_i32((int32_t)ST_TEMP_STR_CAP);
            a[2] = acc.expr;
            a[3] = args[i].in_val.expr;
            acc = val_expr(ctx,
                           ir_expr_native_fn(MPLC_FN_STR_CONCAT2, a, 4,
                                             MPLC_TYPE_STRING),
                           dst.type);
        }
        *out = acc;
        return true;
    }
    {
        /* LEFT(IN,L) RIGHT(IN,L) MID(IN,L,P) INSERT(IN1,IN2,P)
         * DELETE(IN,L,P) REPLACE(IN1,IN2,L,P) */
        static const struct {
            const char *n;
            uint16_t fn;
            int nstr;   /* leading string args */
            int nint;   /* trailing integer args */
        } strfns[] = {
            { "LEFT", MPLC_FN_STR_LEFT, 1, 1 },
            { "RIGHT", MPLC_FN_STR_RIGHT, 1, 1 },
            { "MID", MPLC_FN_STR_MID, 1, 2 },
            { "INSERT", MPLC_FN_STR_INSERT, 2, 1 },
            { "DELETE", MPLC_FN_STR_DELETE, 1, 2 },
            { "REPLACE", MPLC_FN_STR_REPLACE, 2, 2 }
        };
        size_t m;
        for (m = 0; m < sizeof(strfns) / sizeof(strfns[0]); m++) {
            if (strcasecmp(name, strfns[m].n) == 0) {
                int want = strfns[m].nstr + strfns[m].nint;
                st_val_t dst;
                ir_expr_t **a;
                int ai = 0;
                if (parse_call_args(ctx, args, &argc) != 0 || argc != want) {
                    st_err(ctx, "%s expects %d arguments", name, want);
                    *out = val_none(ctx);
                    return true;
                }
                for (i = 0; i < strfns[m].nstr; i++) {
                    if (!check_string_arg(ctx, &args[i].in_val)) {
                        *out = val_none(ctx);
                        return true;
                    }
                }
                dst = temp_string_val(ctx);
                a = arg_array(ctx, want + 2);
                if (!a) { *out = val_none(ctx); return true; }
                a[ai++] = dst.expr;
                a[ai++] = ir_expr_literal_i32((int32_t)ST_TEMP_STR_CAP);
                for (i = 0; i < strfns[m].nstr; i++) {
                    a[ai++] = args[i].in_val.expr;
                }
                for (i = strfns[m].nstr; i < want; i++) {
                    a[ai++] = coerce_val(ctx, args[i].in_val, MPLC_TYPE_DINT).expr;
                }
                *out = val_expr(ctx,
                                ir_expr_native_fn(strfns[m].fn, a, want + 2,
                                                  MPLC_TYPE_STRING),
                                dst.type);
                return true;
            }
        }
    }

    return false;
}

/* ------------------------------------------------------------------ */
/* Primary expressions                                                 */
/* ------------------------------------------------------------------ */

/* Typed literal after IDENT '#': INT#5, BYTE#16#FF, BOOL#TRUE, Color#RED */
static st_val_t parse_typed_literal(st_ctx_t *ctx, const char *type_name)
{
    mplc_type_t elem;
    st_type_t *user;

    if (elem_name_lookup(type_name, &elem)) {
        bool neg = false;
        const st_token_t *t;
        if (accept_sym(ctx, "-")) {
            neg = true;
        }
        t = peek(ctx);
        if (t->kind == ST_TOK_INT_LIT) {
            advance(ctx);
            return val_const_int(ctx, neg ? -t->i64 : t->i64, elem);
        }
        if (t->kind == ST_TOK_REAL_LIT) {
            advance(ctx);
            return val_const_real(ctx, neg ? -t->r64 : t->r64, elem);
        }
        if (t->kind == ST_TOK_IDENT) {
            if (strcasecmp(t->text, "TRUE") == 0) {
                advance(ctx);
                return val_const_int(ctx, 1, elem);
            }
            if (strcasecmp(t->text, "FALSE") == 0) {
                advance(ctx);
                return val_const_int(ctx, 0, elem);
            }
        }
        if (t->kind == ST_TOK_STRING_LIT && elem == MPLC_TYPE_STRING) {
            st_val_t v;
            advance(ctx);
            v = string_literal_val(ctx, (const uint8_t *)t->text, t->text_len);
            return v;
        }
        st_err(ctx, "Invalid typed literal for %s", type_name);
        return val_none(ctx);
    }

    user = type_find(ctx, type_name);
    if (user && user->kind == ST_TYPE_ENUM) {
        const st_token_t *t = peek(ctx);
        if (t->kind == ST_TOK_IDENT) {
            uint32_t i;
            advance(ctx);
            for (i = 0; i < ctx->enum_val_count; i++) {
                if (ctx->enum_vals[i].type == user &&
                    strcasecmp(ctx->enum_vals[i].name, t->text) == 0) {
                    st_val_t v = val_const_int(ctx, ctx->enum_vals[i].value,
                                               MPLC_TYPE_DINT);
                    v.type = user;
                    return v;
                }
            }
            st_err(ctx, "'%s' is not a value of enumeration %s", t->text, type_name);
            return val_none(ctx);
        }
    }
    st_err(ctx, "Unknown type in typed literal: %s", type_name);
    return val_none(ctx);
}

static st_val_t parse_primary_val(st_ctx_t *ctx)
{
    const st_token_t *t = peek(ctx);

    switch (t->kind) {
    case ST_TOK_INT_LIT:
        advance(ctx);
        if (t->i64 >= INT32_MIN && t->i64 <= INT32_MAX) {
            return val_const_int(ctx, t->i64, MPLC_TYPE_DINT);
        }
        return val_const_int(ctx, t->i64, MPLC_TYPE_LINT);
    case ST_TOK_REAL_LIT:
        advance(ctx);
        return val_const_real(ctx, t->r64, MPLC_TYPE_LREAL);
    case ST_TOK_TIME_LIT:
        advance(ctx);
        return val_const_int(ctx, t->i64, MPLC_TYPE_TIME);
    case ST_TOK_DATE_LIT:
        advance(ctx);
        return val_const_int(ctx, t->i64, MPLC_TYPE_DATE);
    case ST_TOK_TOD_LIT:
        advance(ctx);
        return val_const_int(ctx, t->i64, MPLC_TYPE_TOD);
    case ST_TOK_DT_LIT:
        advance(ctx);
        return val_const_int(ctx, t->i64, MPLC_TYPE_DT);
    case ST_TOK_STRING_LIT:
        advance(ctx);
        return string_literal_val(ctx, (const uint8_t *)t->text, t->text_len);
    case ST_TOK_SYMBOL:
        if (accept_sym(ctx, "(")) {
            st_val_t v = parse_expr_val(ctx);
            expect_sym(ctx, ")");
            return v;
        }
        st_err(ctx, "Unexpected '%s' in expression", t->text);
        advance(ctx);
        return val_none(ctx);
    case ST_TOK_IDENT: {
        char name[64];
        strncpy(name, t->text, sizeof(name) - 1U);
        name[sizeof(name) - 1U] = '\0';

        if (strcasecmp(name, "TRUE") == 0) {
            advance(ctx);
            return val_const_int(ctx, 1, MPLC_TYPE_BOOL);
        }
        if (strcasecmp(name, "FALSE") == 0) {
            advance(ctx);
            return val_const_int(ctx, 0, MPLC_TYPE_BOOL);
        }

        /* Typed literal / enum-qualified literal */
        if (peek_n(ctx, 1)->kind == ST_TOK_SYMBOL &&
            strcmp(peek_n(ctx, 1)->text, "#") == 0) {
            advance(ctx); /* name */
            advance(ctx); /* '#' */
            return parse_typed_literal(ctx, name);
        }

        /* Call syntax */
        if (peek_n(ctx, 1)->kind == ST_TOK_SYMBOL &&
            strcmp(peek_n(ctx, 1)->text, "(") == 0 &&
            !var_lookup(ctx, name)) {
            st_pou_info_t *pou = pou_lookup(ctx, name);
            advance(ctx); /* name */
            advance(ctx); /* '(' */
            if (pou) {
                if (pou->kind != IR_POU_FUNCTION) {
                    st_err(ctx, "%s is not a FUNCTION", name);
                    return val_none(ctx);
                }
                if (!pou->parsed) {
                    st_err(ctx, "Recursive call to %s is not allowed", name);
                    return val_none(ctx);
                }
                return parse_function_call(ctx, pou);
            }
            {
                st_val_t out;
                if (parse_std_function(ctx, name, &out)) {
                    return out;
                }
            }
            if (natfb_lookup(name)) {
                st_err(ctx, "%s requires a declared instance", name);
                return val_none(ctx);
            }
            st_err(ctx, "Unknown function '%s'", name);
            return val_none(ctx);
        }

        /* Variable path */
        {
            st_ref_t ref;
            int rr;
            advance(ctx);
            rr = ref_resolve(ctx, name, &ref);
            if (rr == 1) {
                return natfb_field_val(ctx, &ref);
            }
            if (rr == 0) {
                if (ref.base && ref.base->constant && ref.base->has_const_val &&
                    ref.type == ref.base->type && type_is_scalar(ref.type)) {
                    mplc_type_t eff = type_effective(ref.type);
                    if (type_is_real(eff)) {
                        return val_const_real(ctx, ref.base->const_r64, eff);
                    }
                    return val_const_int(ctx, ref.base->const_i64, eff);
                }
                return ref_materialize(ctx, &ref);
            }
            if (rr == -1) {
                st_enum_val_t *ev = enum_val_lookup(ctx, name);
                if (ev) {
                    st_val_t v = val_const_int(ctx, ev->value, MPLC_TYPE_DINT);
                    v.type = ev->type;
                    return v;
                }
                st_err(ctx, "Unknown variable '%s'", name);
            }
            return val_none(ctx);
        }
    }
    default:
        st_err(ctx, "Unexpected token in expression");
        advance(ctx);
        return val_none(ctx);
    }
}

/* ------------------------------------------------------------------ */
/* Statements                                                          */
/* ------------------------------------------------------------------ */

static int parse_stmt(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count);

static int parse_stmt_block(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count,
                            const char **terms, int nterms)
{
    for (;;) {
        int i;
        if (peek(ctx)->kind == ST_TOK_EOF) {
            st_err(ctx, "Unexpected end of file");
            return -1;
        }
        for (i = 0; i < nterms; i++) {
            if (at_kw(ctx, terms[i])) {
                return 0;
            }
        }
        if (parse_stmt(ctx, stmts, count) != 0) {
            return -1;
        }
        if (ctx->error) {
            return -1;
        }
    }
}

/* Build an lvalue for a member of an FB instance reference. */
static st_val_t fb_member_lv(st_ctx_t *ctx, const st_ref_t *inst, st_var_t *m)
{
    st_ref_t r = *inst;
    r.fbinfo = NULL;
    r.is_natfb = false;
    if (r.dyn_addr) {
        r.dyn_addr = ir_expr_binop(IR_BIN_ADD, r.dyn_addr,
                                   ir_expr_literal_i32((int32_t)m->offset),
                                   MPLC_TYPE_DINT);
    } else {
        r.static_off += m->offset;
    }
    r.type = m->type;
    return ref_materialize(ctx, &r);
}

/* Wrap statements in IF en THEN ... END_IF and emit ENO assignment. */
static int finish_en_wrap(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count,
                          ir_stmt_t *body, uint32_t body_count,
                          bool has_en, st_val_t en_val,
                          bool has_eno, st_val_t eno_lv)
{
    if (has_eno) {
        ir_stmt_t st;
        st_val_t v = has_en ? en_val : val_const_int(ctx, 1, MPLC_TYPE_BOOL);
        if (make_assign(ctx, eno_lv, v, &st) != 0) {
            return -1;
        }
        if (append_stmt(stmts, count, &st) != 0) {
            return -1;
        }
    }
    if (has_en) {
        ir_stmt_t st;
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_IF;
        st.u.if_stmt.cond = coerce_val(ctx, en_val, MPLC_TYPE_BOOL).expr;
        st.u.if_stmt.then_stmts = body;
        st.u.if_stmt.then_count = body_count;
        return append_stmt(stmts, count, &st);
    }
    {
        uint32_t i;
        for (i = 0; i < body_count; i++) {
            if (append_stmt(stmts, count, &body[i]) != 0) {
                return -1;
            }
        }
        free(body);
        return 0;
    }
}

/* Native FB invocation statement: instance '(' already consumed. */
static int parse_natfb_call_stmt(st_ctx_t *ctx, st_ref_t *ref,
                                 ir_stmt_t **stmts, uint32_t *count)
{
    const st_natfb_desc_t *desc = ref->natfb;
    st_call_arg_t args[ST_MAX_CALL_ARGS];
    int argc = 0;
    ir_expr_t **params;
    st_val_t param_vals[8];
    bool param_set[8];
    int i, p;
    int positional_idx = 0;
    bool has_en = false, has_eno = false;
    st_val_t en_val, eno_lv;
    ir_stmt_t *body = NULL;
    uint32_t body_count = 0;
    ir_stmt_t call_st;

    memset(&en_val, 0, sizeof(en_val));
    memset(&eno_lv, 0, sizeof(eno_lv));
    memset(param_set, 0, sizeof(param_set));

    if (!desc) {
        st_err(ctx, "Unknown function block type");
        return -1;
    }
    if (parse_call_args(ctx, args, &argc) != 0) {
        return -1;
    }

    for (i = 0; i < argc; i++) {
        st_call_arg_t *a = &args[i];
        if (a->name[0] != '\0' && strcasecmp(a->name, "EN") == 0) {
            has_en = true;
            en_val = a->in_val;
            continue;
        }
        if (a->name[0] != '\0' && strcasecmp(a->name, "ENO") == 0) {
            if (!a->is_output) {
                st_err(ctx, "ENO must use '=>'");
                return -1;
            }
            has_eno = true;
            eno_lv = a->out_lv;
            continue;
        }
        if (a->is_output) {
            /* Q => x style output binding */
            int f;
            bool found = false;
            for (f = 0; f < desc->output_count; f++) {
                if (strcasecmp(a->name, desc->outputs[f].name) == 0) {
                    st_ref_t fref = *ref;
                    ir_stmt_t st;
                    st_val_t fv;
                    fref.type = type_elem(ctx, desc->outputs[f].type);
                    fref.bit = desc->outputs[f].field;
                    fv = natfb_field_val(ctx, &fref);
                    if (make_assign(ctx, a->out_lv, fv, &st) != 0) {
                        return -1;
                    }
                    append_stmt(&body, &body_count, &st); /* after call below */
                    found = true;
                    break;
                }
            }
            if (!found) {
                st_err(ctx, "Unknown output '%s' on %s", a->name, desc->name);
                return -1;
            }
            continue;
        }
        /* input */
        {
            int pin = -1;
            if (a->name[0] != '\0') {
                for (p = 0; p < desc->input_count; p++) {
                    if (strcasecmp(a->name, desc->inputs[p].pin) == 0) {
                        pin = p;
                        break;
                    }
                }
                if (pin < 0) {
                    st_err(ctx, "Unknown input '%s' on %s", a->name, desc->name);
                    return -1;
                }
            } else {
                pin = positional_idx++;
                if (pin >= desc->input_count) {
                    st_err(ctx, "Too many arguments for %s", desc->name);
                    return -1;
                }
            }
            param_vals[pin] = a->in_val;
            param_set[pin] = true;
        }
    }

    params = arg_array(ctx, desc->input_count);
    if (!params) {
        return -1;
    }
    for (p = 0; p < desc->input_count; p++) {
        mplc_type_t pt = desc->inputs[p].type;
        st_val_t v;
        if (param_set[p]) {
            v = coerce_val(ctx, param_vals[p], pt);
        } else {
            v = val_const_int(ctx, 0, pt);
        }
        if (pt == MPLC_TYPE_TIME) {
            /* runtime native FBs take PT as DINT milliseconds */
            if (v.is_const) {
                v = val_const_int(ctx, v.ci, MPLC_TYPE_DINT);
            } else {
                v.expr = ir_expr_conv(v.expr, MPLC_TYPE_TIME, MPLC_TYPE_DINT);
            }
        }
        params[p] = v.expr;
    }

    memset(&call_st, 0, sizeof(call_st));
    call_st.kind = IR_STMT_EXPR;
    call_st.u.expr = ir_expr_call_native_fb(desc->fb, ref->natfb_off, params,
                                            desc->input_count);
    if (ref->natfb_addr) {
        call_st.u.expr->left = ref->natfb_addr;
    }
    /* call first, then output copies */
    {
        ir_stmt_t *full = NULL;
        uint32_t full_count = 0;
        uint32_t k;
        append_stmt(&full, &full_count, &call_st);
        for (k = 0; k < body_count; k++) {
            append_stmt(&full, &full_count, &body[k]);
        }
        free(body);
        return finish_en_wrap(ctx, stmts, count, full, full_count,
                              has_en, en_val, has_eno, eno_lv);
    }
}

/* User FB invocation statement: instance '(' already consumed. */
static int parse_userfb_call_stmt(st_ctx_t *ctx, st_ref_t *ref,
                                  ir_stmt_t **stmts, uint32_t *count)
{
    st_pou_info_t *fb = ref->fbinfo;
    st_call_arg_t args[ST_MAX_CALL_ARGS];
    int argc = 0;
    ir_stmt_t *arg_stores = NULL;
    uint32_t arg_store_count = 0;
    ir_stmt_t *out_stores = NULL;
    uint32_t out_store_count = 0;
    int i;
    int positional_idx = 0;
    bool has_en = false, has_eno = false;
    st_val_t en_val, eno_lv;
    ir_stmt_t call_st;
    ir_stmt_t *body = NULL;
    uint32_t body_count = 0;

    memset(&en_val, 0, sizeof(en_val));
    memset(&eno_lv, 0, sizeof(eno_lv));

    if (!fb->parsed) {
        st_err(ctx, "Recursive call to %s is not allowed", fb->name);
        return -1;
    }
    if (parse_call_args(ctx, args, &argc) != 0) {
        return -1;
    }

    for (i = 0; i < argc; i++) {
        st_call_arg_t *a = &args[i];
        st_var_t *param = NULL;

        if (a->name[0] != '\0' && strcasecmp(a->name, "EN") == 0) {
            has_en = true;
            en_val = a->in_val;
            continue;
        }
        if (a->name[0] != '\0' && strcasecmp(a->name, "ENO") == 0) {
            if (!a->is_output) {
                st_err(ctx, "ENO must use '=>'");
                return -1;
            }
            has_eno = true;
            eno_lv = a->out_lv;
            continue;
        }

        if (a->name[0] != '\0') {
            param = scope_find(&fb->scope, a->name);
            if (!param || (param->vclass != ST_VC_INPUT &&
                           param->vclass != ST_VC_OUTPUT &&
                           param->vclass != ST_VC_INOUT)) {
                st_err(ctx, "No parameter '%s' on %s", a->name, fb->name);
                return -1;
            }
        } else {
            uint32_t k;
            int seen = 0;
            for (k = 0; k < fb->scope.count; k++) {
                if (fb->scope.vars[k].vclass == ST_VC_INPUT) {
                    if (seen == positional_idx) {
                        param = &fb->scope.vars[k];
                        break;
                    }
                    seen++;
                }
            }
            positional_idx++;
            if (!param) {
                st_err(ctx, "Too many positional arguments for %s", fb->name);
                return -1;
            }
        }

        if (a->is_output || param->vclass == ST_VC_OUTPUT) {
            ir_stmt_t st;
            st_val_t pv;
            if (!a->is_output) {
                st_err(ctx, "Output parameter '%s' requires '=>'", param->name);
                return -1;
            }
            pv = fb_member_lv(ctx, ref, param);
            if (make_assign(ctx, a->out_lv, pv, &st) != 0) {
                return -1;
            }
            append_stmt(&out_stores, &out_store_count, &st);
        } else {
            ir_stmt_t st;
            st_val_t dst = fb_member_lv(ctx, ref, param);
            if (make_assign(ctx, dst, a->in_val, &st) != 0) {
                return -1;
            }
            append_stmt(&arg_stores, &arg_store_count, &st);
            if (param->vclass == ST_VC_INOUT) {
                ir_stmt_t stout;
                st_val_t pv = fb_member_lv(ctx, ref, param);
                if (!a->in_val.lvalue && !a->in_val.aggregate) {
                    st_err(ctx, "VAR_IN_OUT argument must be a variable");
                    return -1;
                }
                if (make_assign(ctx, a->in_val, pv, &stout) != 0) {
                    return -1;
                }
                append_stmt(&out_stores, &out_store_count, &stout);
            }
        }
    }

    memset(&call_st, 0, sizeof(call_st));
    call_st.kind = IR_STMT_EXPR;
    call_st.u.expr = ir_expr_call(fb->pou_id, true, ref_addr_expr(ctx, ref),
                                  arg_stores, arg_store_count,
                                  out_stores, out_store_count,
                                  NULL, MPLC_TYPE_BOOL);
    append_stmt(&body, &body_count, &call_st);
    return finish_en_wrap(ctx, stmts, count, body, body_count,
                          has_en, en_val, has_eno, eno_lv);
}

/* ------------------------------------------------------------------ */
/* CASE label lookahead                                                */
/* ------------------------------------------------------------------ */

static bool token_starts_case_label(st_ctx_t *ctx)
{
    uint32_t idx = ctx->pos;
    /* scan: [-] (int | ident [# ident]) { (',' | '..') [-] ... } ':' */
    for (;;) {
        const st_token_t *t = &ctx->toks.toks[idx];
        if (t->kind == ST_TOK_SYMBOL && strcmp(t->text, "-") == 0) {
            idx++;
            t = &ctx->toks.toks[idx];
        }
        if (t->kind == ST_TOK_INT_LIT) {
            idx++;
        } else if (t->kind == ST_TOK_IDENT) {
            idx++;
            if (ctx->toks.toks[idx].kind == ST_TOK_SYMBOL &&
                strcmp(ctx->toks.toks[idx].text, "#") == 0) {
                idx++;
                if (ctx->toks.toks[idx].kind != ST_TOK_IDENT &&
                    ctx->toks.toks[idx].kind != ST_TOK_INT_LIT) {
                    return false;
                }
                idx++;
            }
        } else {
            return false;
        }
        {
            const st_token_t *n = &ctx->toks.toks[idx];
            if (n->kind != ST_TOK_SYMBOL) {
                return false;
            }
            if (strcmp(n->text, ":") == 0) {
                return true;
            }
            if (strcmp(n->text, ",") == 0 || strcmp(n->text, "..") == 0) {
                idx++;
                continue;
            }
            return false;
        }
    }
}

static bool parse_const_i64(st_ctx_t *ctx, int64_t *out)
{
    st_val_t v = parse_expr_val(ctx);
    if (!v.is_const || type_is_real(type_effective(v.type))) {
        st_err(ctx, "Constant integer expression required");
        return false;
    }
    *out = v.ci;
    return true;
}

static int parse_stmt_body(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count);

/* Every statement a source statement expands to belongs to the line it starts on. */
static int parse_stmt(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count)
{
    const uint32_t first = *count;
    const uint32_t line = cur_line(ctx) + ctx->line_base;
    uint32_t i;
    int rc = parse_stmt_body(ctx, stmts, count);
    for (i = first; i < *count; i++) {
        if ((*stmts)[i].loc.line == 0U) {
            (*stmts)[i].loc.line = line;
        }
    }
    return rc;
}

static int parse_stmt_body(st_ctx_t *ctx, ir_stmt_t **stmts, uint32_t *count)
{
    if (accept_sym(ctx, ";")) {
        return 0;
    }

    if (accept_kw(ctx, "IF")) {
        ir_stmt_t st;
        ir_if_t *level;
        ir_stmt_t root;
        static const char *terms[] = { "ELSIF", "ELSE", "END_IF" };
        memset(&root, 0, sizeof(root));
        root.kind = IR_STMT_IF;
        root.u.if_stmt.cond = coerce_val(ctx, parse_expr_val(ctx), MPLC_TYPE_BOOL).expr;
        if (!expect_kw(ctx, "THEN")) return -1;
        if (parse_stmt_block(ctx, &root.u.if_stmt.then_stmts,
                             &root.u.if_stmt.then_count, terms, 3) != 0) {
            return -1;
        }
        level = &root.u.if_stmt;
        while (accept_kw(ctx, "ELSIF")) {
            ir_stmt_t nested;
            memset(&nested, 0, sizeof(nested));
            nested.kind = IR_STMT_IF;
            nested.u.if_stmt.cond =
                coerce_val(ctx, parse_expr_val(ctx), MPLC_TYPE_BOOL).expr;
            if (!expect_kw(ctx, "THEN")) return -1;
            if (parse_stmt_block(ctx, &nested.u.if_stmt.then_stmts,
                                 &nested.u.if_stmt.then_count, terms, 3) != 0) {
                return -1;
            }
            if (append_stmt(&level->else_stmts, &level->else_count, &nested) != 0) {
                return -1;
            }
            level = &level->else_stmts[level->else_count - 1U].u.if_stmt;
        }
        if (accept_kw(ctx, "ELSE")) {
            static const char *eterms[] = { "END_IF" };
            if (parse_stmt_block(ctx, &level->else_stmts, &level->else_count,
                                 eterms, 1) != 0) {
                return -1;
            }
        }
        if (!expect_kw(ctx, "END_IF")) return -1;
        accept_sym(ctx, ";");
        st = root;
        return append_stmt(stmts, count, &st);
    }

    if (accept_kw(ctx, "CASE")) {
        ir_stmt_t st;
        st_val_t sel = parse_expr_val(ctx);
        mplc_type_t sel_t = type_effective(sel.type);
        uint32_t tmp_off;
        ir_case_t cs;
        memset(&cs, 0, sizeof(cs));

        if (!type_is_any_int(sel_t) && sel.type->kind != ST_TYPE_ENUM &&
            sel_t != MPLC_TYPE_BOOL) {
            st_err(ctx, "CASE selector must be an integer or enumeration");
            return -1;
        }
        if (!expect_kw(ctx, "OF")) return -1;

        /* stash selector into a temp so it is evaluated exactly once */
        tmp_off = alloc_temp(ctx, sel_t);
        {
            ir_stmt_t asn;
            memset(&asn, 0, sizeof(asn));
            asn.kind = IR_STMT_ASSIGN;
            asn.u.assign.target = ir_expr_var(tmp_off, sel_t);
            asn.u.assign.value = sel.expr;
            if (append_stmt(stmts, count, &asn) != 0) return -1;
        }
        cs.selector = ir_expr_var(tmp_off, sel_t);

        while (!at_kw(ctx, "ELSE") && !at_kw(ctx, "END_CASE")) {
            ir_case_branch_t br;
            static const char *terms[] = { "ELSE", "END_CASE" };
            memset(&br, 0, sizeof(br));
            /* label list */
            for (;;) {
                int64_t lo, hi;
                ir_case_label_t lab;
                if (!parse_const_i64(ctx, &lo)) return -1;
                hi = lo;
                if (accept_sym(ctx, "..")) {
                    if (!parse_const_i64(ctx, &hi)) return -1;
                }
                lab.lo = lo;
                lab.hi = hi;
                {
                    ir_case_label_t *nl = (ir_case_label_t *)realloc(
                        br.labels, (br.label_count + 1U) * sizeof(*nl));
                    if (!nl) return -1;
                    br.labels = nl;
                    br.labels[br.label_count++] = lab;
                }
                if (accept_sym(ctx, ",")) continue;
                break;
            }
            if (!expect_sym(ctx, ":")) return -1;
            /* branch body: until next label / ELSE / END_CASE */
            for (;;) {
                if (at_kw(ctx, "ELSE") || at_kw(ctx, "END_CASE")) break;
                if (token_starts_case_label(ctx)) break;
                if (peek(ctx)->kind == ST_TOK_EOF) {
                    st_err(ctx, "Unexpected end of file in CASE");
                    return -1;
                }
                if (parse_stmt(ctx, &br.body, &br.body_count) != 0) return -1;
                if (ctx->error) return -1;
            }
            (void)terms;
            {
                ir_case_branch_t *nb = (ir_case_branch_t *)realloc(
                    cs.branches, (cs.branch_count + 1U) * sizeof(*nb));
                if (!nb) return -1;
                cs.branches = nb;
                cs.branches[cs.branch_count++] = br;
            }
        }
        if (accept_kw(ctx, "ELSE")) {
            static const char *eterms[] = { "END_CASE" };
            if (parse_stmt_block(ctx, &cs.else_stmts, &cs.else_count, eterms, 1) != 0) {
                return -1;
            }
        }
        if (!expect_kw(ctx, "END_CASE")) return -1;
        accept_sym(ctx, ";");
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_CASE;
        st.u.case_stmt = cs;
        return append_stmt(stmts, count, &st);
    }

    if (accept_kw(ctx, "FOR")) {
        const st_token_t *vt = peek(ctx);
        st_var_t *v;
        mplc_type_t vt_eff;
        ir_for_t f;
        ir_stmt_t st;
        st_val_t init, endv, byv;
        static const char *terms[] = { "END_FOR" };
        memset(&f, 0, sizeof(f));

        if (vt->kind != ST_TOK_IDENT) {
            st_err(ctx, "FOR requires a control variable");
            return -1;
        }
        advance(ctx);
        v = var_lookup(ctx, vt->text);
        if (!v || !type_is_scalar(v->type) ||
            !type_is_any_int(type_effective(v->type))) {
            st_err(ctx, "FOR control variable must be an integer variable");
            return -1;
        }
        vt_eff = type_effective(v->type);
        f.var = v->inst_rel ? ir_expr_inst_var(v->offset, vt_eff)
                            : ir_expr_var(v->offset, vt_eff);
        if (!expect_sym(ctx, ":=")) return -1;
        init = coerce_val(ctx, parse_expr_val(ctx), vt_eff);
        f.init = init.expr;
        if (!expect_kw(ctx, "TO")) return -1;
        endv = coerce_val(ctx, parse_expr_val(ctx), vt_eff);
        if (accept_kw(ctx, "BY")) {
            byv = coerce_val(ctx, parse_expr_val(ctx), vt_eff);
        } else {
            byv = coerce_val(ctx, val_const_int(ctx, 1, MPLC_TYPE_DINT), vt_eff);
        }
        f.by_sign = byv.is_const ? (byv.ci < 0 ? -1 : 1) : 0;
        /* stash end/by in temps (evaluated once, side-effect free in loop) */
        {
            uint32_t end_off = alloc_temp(ctx, vt_eff);
            uint32_t by_off = alloc_temp(ctx, vt_eff);
            ir_stmt_t asn;
            memset(&asn, 0, sizeof(asn));
            asn.kind = IR_STMT_ASSIGN;
            asn.u.assign.target = ir_expr_var(end_off, vt_eff);
            asn.u.assign.value = endv.expr;
            if (append_stmt(stmts, count, &asn) != 0) return -1;
            asn.u.assign.target = ir_expr_var(by_off, vt_eff);
            asn.u.assign.value = byv.expr;
            if (append_stmt(stmts, count, &asn) != 0) return -1;
            f.end = ir_expr_var(end_off, vt_eff);
            f.by = ir_expr_var(by_off, vt_eff);
        }
        if (!expect_kw(ctx, "DO")) return -1;
        if (parse_stmt_block(ctx, &f.body, &f.body_count, terms, 1) != 0) {
            return -1;
        }
        if (!expect_kw(ctx, "END_FOR")) return -1;
        accept_sym(ctx, ";");
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_FOR;
        st.u.for_stmt = f;
        return append_stmt(stmts, count, &st);
    }

    if (accept_kw(ctx, "WHILE")) {
        ir_stmt_t st;
        static const char *terms[] = { "END_WHILE" };
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_WHILE;
        st.u.while_stmt.cond =
            coerce_val(ctx, parse_expr_val(ctx), MPLC_TYPE_BOOL).expr;
        if (!expect_kw(ctx, "DO")) return -1;
        if (parse_stmt_block(ctx, &st.u.while_stmt.body,
                             &st.u.while_stmt.body_count, terms, 1) != 0) {
            return -1;
        }
        if (!expect_kw(ctx, "END_WHILE")) return -1;
        accept_sym(ctx, ";");
        return append_stmt(stmts, count, &st);
    }

    if (accept_kw(ctx, "REPEAT")) {
        ir_stmt_t st;
        static const char *terms[] = { "UNTIL" };
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_REPEAT;
        if (parse_stmt_block(ctx, &st.u.repeat_stmt.body,
                             &st.u.repeat_stmt.body_count, terms, 1) != 0) {
            return -1;
        }
        if (!expect_kw(ctx, "UNTIL")) return -1;
        st.u.repeat_stmt.until_cond =
            coerce_val(ctx, parse_expr_val(ctx), MPLC_TYPE_BOOL).expr;
        accept_sym(ctx, ";");
        if (!expect_kw(ctx, "END_REPEAT")) return -1;
        accept_sym(ctx, ";");
        return append_stmt(stmts, count, &st);
    }

    if (accept_kw(ctx, "EXIT")) {
        ir_stmt_t st;
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_EXIT;
        accept_sym(ctx, ";");
        return append_stmt(stmts, count, &st);
    }
    if (accept_kw(ctx, "CONTINUE")) {
        ir_stmt_t st;
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_CONTINUE;
        accept_sym(ctx, ";");
        return append_stmt(stmts, count, &st);
    }
    if (accept_kw(ctx, "RETURN")) {
        ir_stmt_t st;
        memset(&st, 0, sizeof(st));
        st.kind = IR_STMT_RETURN;
        accept_sym(ctx, ";");
        return append_stmt(stmts, count, &st);
    }

    if (peek(ctx)->kind == ST_TOK_IDENT) {
        char name[64];
        strncpy(name, peek(ctx)->text, sizeof(name) - 1U);
        name[sizeof(name) - 1U] = '\0';

        if (is_keyword(name)) {
            st_err(ctx, "Unexpected keyword '%s'", name);
            return -1;
        }

        /* Function or standard-function call statement */
        if (!var_lookup(ctx, name) &&
            peek_n(ctx, 1)->kind == ST_TOK_SYMBOL &&
            strcmp(peek_n(ctx, 1)->text, "(") == 0) {
            st_pou_info_t *pou = pou_lookup(ctx, name);
            advance(ctx); /* name */
            advance(ctx); /* '(' */
            if (pou && pou->kind == IR_POU_FUNCTION) {
                st_val_t v;
                ir_stmt_t st;
                if (!pou->parsed) {
                    st_err(ctx, "Recursive call to %s is not allowed", name);
                    return -1;
                }
                v = parse_function_call(ctx, pou);
                memset(&st, 0, sizeof(st));
                st.kind = IR_STMT_EXPR;
                st.u.expr = v.expr;
                accept_sym(ctx, ";");
                return append_stmt(stmts, count, &st);
            }
            {
                st_val_t out;
                if (parse_std_function(ctx, name, &out)) {
                    ir_stmt_t st;
                    memset(&st, 0, sizeof(st));
                    st.kind = IR_STMT_EXPR;
                    st.u.expr = out.expr;
                    accept_sym(ctx, ";");
                    if (out.is_const) {
                        return 0; /* pure constant, nothing to run */
                    }
                    return append_stmt(stmts, count, &st);
                }
            }
            st_err(ctx, "Unknown callable '%s'", name);
            return -1;
        }

        /* Variable path: assignment or FB invocation */
        {
            st_ref_t ref;
            int rr;
            advance(ctx);
            rr = ref_resolve(ctx, name, &ref);
            if (rr == -1) {
                st_err(ctx, "Unknown variable '%s'", name);
                return -1;
            }
            if (rr < 0) {
                return -1;
            }
            if (rr == 1) {
                st_err(ctx, "Function block output is read-only");
                return -1;
            }
            if (at_sym(ctx, "(")) {
                int rc;
                advance(ctx);
                if (ref.is_natfb) {
                    rc = parse_natfb_call_stmt(ctx, &ref, stmts, count);
                } else if (ref.fbinfo) {
                    rc = parse_userfb_call_stmt(ctx, &ref, stmts, count);
                } else {
                    st_err(ctx, "'%s' is not callable", name);
                    return -1;
                }
                accept_sym(ctx, ";");
                return rc;
            }
            if (accept_sym(ctx, ":=")) {
                st_val_t dst = ref_materialize(ctx, &ref);
                st_val_t src = parse_expr_val(ctx);
                ir_stmt_t st;
                if (ref.base && ref.base->constant) {
                    st_err(ctx, "Cannot assign to CONSTANT '%s'", name);
                    return -1;
                }
                if (make_assign(ctx, dst, src, &st) != 0) {
                    return -1;
                }
                accept_sym(ctx, ";");
                return append_stmt(stmts, count, &st);
            }
            st_err(ctx, "Expected ':=' after variable");
            return -1;
        }
    }

    st_err(ctx, "Unexpected token '%s'", peek(ctx)->text);
    return -1;
}

/* ------------------------------------------------------------------ */
/* Type references                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    st_type_t *type;      /* NULL when native_fb >= 0 */
    int        native_fb; /* -1 or mplc_native_fb_t */
} st_typeref_t;

static bool parse_type_ref(st_ctx_t *ctx, st_typeref_t *out);

static st_type_t *parse_array_type(st_ctx_t *ctx)
{
    st_type_t *t;
    int32_t lo[ST_MAX_DIMS], hi[ST_MAX_DIMS];
    int ndims = 0;
    st_typeref_t elem;

    if (!expect_sym(ctx, "[")) return NULL;
    for (;;) {
        int64_t l, h;
        if (ndims >= ST_MAX_DIMS) {
            st_err(ctx, "Too many array dimensions (max %d)", ST_MAX_DIMS);
            return NULL;
        }
        if (!parse_const_i64(ctx, &l)) return NULL;
        if (!expect_sym(ctx, "..")) return NULL;
        if (!parse_const_i64(ctx, &h)) return NULL;
        if (h < l) {
            st_err(ctx, "Invalid array range %lld..%lld", (long long)l, (long long)h);
            return NULL;
        }
        lo[ndims] = (int32_t)l;
        hi[ndims] = (int32_t)h;
        ndims++;
        if (accept_sym(ctx, ",")) continue;
        break;
    }
    if (!expect_sym(ctx, "]")) return NULL;
    if (!expect_kw(ctx, "OF")) return NULL;
    if (!parse_type_ref(ctx, &elem) || elem.native_fb >= 0 || !elem.type) {
        st_err(ctx, "Invalid array element type");
        return NULL;
    }
    t = type_new(ctx);
    if (!t) return NULL;
    snprintf(t->name, sizeof(t->name), "@ARR%u", ctx->type_count);
    t->kind = ST_TYPE_ARRAY;
    t->base = elem.type;
    t->ndims = ndims;
    {
        int d;
        uint32_t total = 1U;
        for (d = 0; d < ndims; d++) {
            t->lo[d] = lo[d];
            t->hi[d] = hi[d];
            total *= (uint32_t)(hi[d] - lo[d] + 1);
        }
        t->size = total * elem.type->size;
        t->align = elem.type->align;
    }
    return t;
}

static bool parse_type_ref(st_ctx_t *ctx, st_typeref_t *out)
{
    const st_token_t *t = peek(ctx);
    out->type = NULL;
    out->native_fb = -1;

    if (t->kind != ST_TOK_IDENT) {
        st_err(ctx, "Expected a type name");
        return false;
    }

    if (accept_kw(ctx, "ARRAY")) {
        out->type = parse_array_type(ctx);
        return out->type != NULL;
    }

    if (accept_kw(ctx, "STRING") || accept_kw(ctx, "WSTRING")) {
        uint32_t cap = MPLC_STRING_DEFAULT_LEN;
        if (accept_sym(ctx, "[")) {
            int64_t n;
            if (!parse_const_i64(ctx, &n)) return false;
            if (n < 1 || n > (int64_t)ST_TEMP_STR_CAP) {
                st_err(ctx, "STRING length must be 1..%u", ST_TEMP_STR_CAP);
                return false;
            }
            cap = (uint32_t)n;
            if (!expect_sym(ctx, "]")) return false;
        }
        out->type = type_string_cap(ctx, cap);
        return out->type != NULL;
    }

    {
        mplc_type_t elem;
        if (elem_name_lookup(t->text, &elem)) {
            advance(ctx);
            out->type = type_elem(ctx, elem);
            return out->type != NULL;
        }
    }

    {
        const st_natfb_desc_t *nf = natfb_lookup(t->text);
        if (nf) {
            advance(ctx);
            out->native_fb = (int)nf->fb;
            return true;
        }
    }

    {
        st_type_t *ut = type_find(ctx, t->text);
        if (ut) {
            advance(ctx);
            out->type = ut;
            return true;
        }
    }

    st_err(ctx, "Unknown type '%s'", t->text);
    return false;
}

/* ------------------------------------------------------------------ */
/* Initializers                                                        */
/* ------------------------------------------------------------------ */

/* Emit an init-POU assignment for an absolute scalar variable. */
static void emit_abs_scalar_init(st_ctx_t *ctx, uint32_t offset, st_type_t *type,
                                 st_val_t v, ir_stmt_t **list, uint32_t *count)
{
    mplc_type_t eff = type_effective(type);
    ir_stmt_t st;
    st_val_t dst;
    memset(&dst, 0, sizeof(dst));
    dst.expr = ir_expr_var(offset, eff);
    if (eff == MPLC_TYPE_STRING) {
        dst.expr->str_cap = type->str_cap;
    }
    dst.type = type;
    dst.lvalue = true;
    if (make_assign(ctx, dst, v, &st) == 0) {
        append_stmt(list, count, &st);
    }
}

/* Parse initializer for a type at an absolute data offset. When list is
 * NULL, only scalar constants are accepted and returned via out_val. */
static bool parse_initializer(st_ctx_t *ctx, st_type_t *type, uint32_t offset,
                              ir_stmt_t **list, uint32_t *count, st_val_t *out_val);

static bool parse_array_initializer(st_ctx_t *ctx, st_type_t *arr, uint32_t offset,
                                    ir_stmt_t **list, uint32_t *count)
{
    uint32_t total = arr->size / arr->base->size;
    uint32_t idx = 0;
    if (!expect_sym(ctx, "[")) return false;
    while (!at_sym(ctx, "]")) {
        uint32_t repeat = 1U;
        /* repetition: n(value) */
        if (peek(ctx)->kind == ST_TOK_INT_LIT &&
            peek_n(ctx, 1)->kind == ST_TOK_SYMBOL &&
            strcmp(peek_n(ctx, 1)->text, "(") == 0) {
            repeat = (uint32_t)peek(ctx)->i64;
            advance(ctx);
            advance(ctx);
            {
                st_val_t v = parse_expr_val(ctx);
                uint32_t r;
                if (!expect_sym(ctx, ")")) return false;
                for (r = 0; r < repeat && idx < total; r++, idx++) {
                    emit_abs_scalar_init(ctx, offset + idx * arr->base->size,
                                         arr->base, v, list, count);
                }
            }
        } else {
            if (idx >= total) {
                st_err(ctx, "Too many array initializer elements");
                return false;
            }
            if (arr->base->kind == ST_TYPE_ARRAY ||
                arr->base->kind == ST_TYPE_STRUCT) {
                if (!parse_initializer(ctx, arr->base,
                                       offset + idx * arr->base->size,
                                       list, count, NULL)) {
                    return false;
                }
                idx++;
            } else {
                st_val_t v = parse_expr_val(ctx);
                emit_abs_scalar_init(ctx, offset + idx * arr->base->size,
                                     arr->base, v, list, count);
                idx++;
            }
        }
        if (accept_sym(ctx, ",")) continue;
        break;
    }
    return expect_sym(ctx, "]");
}

static bool parse_struct_initializer(st_ctx_t *ctx, st_type_t *stype, uint32_t offset,
                                     ir_stmt_t **list, uint32_t *count)
{
    if (!expect_sym(ctx, "(")) return false;
    while (!at_sym(ctx, ")")) {
        const st_token_t *ft = peek(ctx);
        uint32_t f;
        bool found = false;
        if (ft->kind != ST_TOK_IDENT) {
            st_err(ctx, "Expected field name in structure initializer");
            return false;
        }
        advance(ctx);
        if (!expect_sym(ctx, ":=")) return false;
        for (f = 0; f < stype->field_count; f++) {
            if (strcasecmp(stype->fields[f].name, ft->text) == 0) {
                st_field_t *fd = &stype->fields[f];
                if (fd->type->kind == ST_TYPE_ARRAY) {
                    if (!parse_array_initializer(ctx, fd->type,
                                                 offset + fd->offset, list, count)) {
                        return false;
                    }
                } else if (fd->type->kind == ST_TYPE_STRUCT) {
                    if (!parse_struct_initializer(ctx, fd->type,
                                                  offset + fd->offset, list, count)) {
                        return false;
                    }
                } else {
                    st_val_t v = parse_expr_val(ctx);
                    emit_abs_scalar_init(ctx, offset + fd->offset, fd->type, v,
                                         list, count);
                }
                found = true;
                break;
            }
        }
        if (!found) {
            st_err(ctx, "No field '%s' in structure", ft->text);
            return false;
        }
        if (accept_sym(ctx, ",")) continue;
        break;
    }
    return expect_sym(ctx, ")");
}

static bool parse_initializer(st_ctx_t *ctx, st_type_t *type, uint32_t offset,
                              ir_stmt_t **list, uint32_t *count, st_val_t *out_val)
{
    if (type->kind == ST_TYPE_ARRAY) {
        if (!list) {
            st_err(ctx, "Array initializer not allowed here");
            return false;
        }
        return parse_array_initializer(ctx, type, offset, list, count);
    }
    if (type->kind == ST_TYPE_STRUCT) {
        if (!list) {
            st_err(ctx, "Structure initializer not allowed here");
            return false;
        }
        return parse_struct_initializer(ctx, type, offset, list, count);
    }
    {
        st_val_t v = parse_expr_val(ctx);
        if (out_val) {
            *out_val = v;
        }
        if (list) {
            emit_abs_scalar_init(ctx, offset, type, v, list, count);
        }
        return true;
    }
}

/* ------------------------------------------------------------------ */
/* FB instantiation (recursive walk for native FB members + inits)     */
/* ------------------------------------------------------------------ */

static int32_t alloc_native_fb_instance(st_ctx_t *ctx, mplc_native_fb_t fb)
{
    uint32_t size = mplc_stdlib_instance_size(fb);
    int32_t off;
    ctx->fb_arena_cursor = align_up(ctx->fb_arena_cursor, 8U);
    off = (int32_t)ctx->fb_arena_cursor;
    ctx->fb_arena_cursor += size > 0U ? size : 8U;
    ir_module_add_fb_instance(ctx->mod, fb, off,
                              (uint16_t)ctx->mod->fb_instance_count);
    return off;
}

static void instantiate_fb(st_ctx_t *ctx, st_pou_info_t *fb, uint32_t abs_off)
{
    uint32_t i;
    for (i = 0; i < fb->scope.count; i++) {
        st_var_t *m = &fb->scope.vars[i];
        if (!m->inst_rel) {
            continue;
        }
        if (m->native_fb >= 0) {
            int32_t arena = alloc_native_fb_instance(ctx, (mplc_native_fb_t)m->native_fb);
            ir_stmt_t st;
            memset(&st, 0, sizeof(st));
            st.kind = IR_STMT_ASSIGN;
            st.u.assign.target = ir_expr_var(abs_off + m->slot_member, MPLC_TYPE_DINT);
            st.u.assign.value = ir_expr_literal_i32(arena);
            init_append(ctx, &st);
        } else if (m->type && m->type->kind == ST_TYPE_FB) {
            instantiate_fb(ctx, &ctx->pous[m->type->pou_index], abs_off + m->offset);
        } else if (m->has_const_val && type_is_scalar(m->type)) {
            mplc_type_t eff = type_effective(m->type);
            ir_stmt_t st;
            memset(&st, 0, sizeof(st));
            st.kind = IR_STMT_ASSIGN;
            st.u.assign.target = ir_expr_var(abs_off + m->offset, eff);
            if (type_is_real(eff)) {
                st.u.assign.value = ir_expr_literal_r64(m->const_r64, eff);
            } else if (mplc_type_class(eff) == MPLC_CLASS_I64) {
                st.u.assign.value = ir_expr_literal_i64(m->const_i64, eff);
            } else if (eff == MPLC_TYPE_BOOL) {
                st.u.assign.value = ir_expr_literal_bool(m->const_i64 != 0);
            } else {
                st.u.assign.value = ir_expr_literal_typed_i32((int32_t)m->const_i64, eff);
            }
            init_append(ctx, &st);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Direct addresses (%IX0.0, %QW2, %MW4, ...)                          */
/* ------------------------------------------------------------------ */

typedef struct {
    char     area;      /* 'I', 'Q', 'M' */
    char     size;      /* 'X', 'B', 'W', 'D', 'L' */
    uint32_t index;
    uint32_t bit;
    bool     has_bit;
} st_address_t;

static bool parse_direct_address(st_ctx_t *ctx, st_address_t *out)
{
    const st_token_t *t;
    const char *p;

    memset(out, 0, sizeof(*out));
    if (!expect_sym(ctx, "%")) return false;
    t = peek(ctx);
    if (t->kind != ST_TOK_IDENT) {
        st_err(ctx, "Invalid direct address");
        return false;
    }
    /* Lexer splits "%IX0" into IDENT "IX0"; ".0" continues as tokens. */
    p = t->text;
    out->area = (char)toupper((unsigned char)*p++);
    if (out->area != 'I' && out->area != 'Q' && out->area != 'M') {
        st_err(ctx, "Unsupported address area '%c'", out->area);
        return false;
    }
    out->size = 'X';
    if (*p && !isdigit((unsigned char)*p)) {
        out->size = (char)toupper((unsigned char)*p++);
        if (out->size != 'X' && out->size != 'B' && out->size != 'W' &&
            out->size != 'D' && out->size != 'L') {
            st_err(ctx, "Unsupported address size '%c'", out->size);
            return false;
        }
    }
    if (!isdigit((unsigned char)*p)) {
        st_err(ctx, "Invalid direct address");
        return false;
    }
    out->index = (uint32_t)strtoul(p, NULL, 10);
    advance(ctx);
    if (at_sym(ctx, ".")) {
        const st_token_t *bt = peek_n(ctx, 1);
        if (bt->kind == ST_TOK_INT_LIT) {
            advance(ctx);
            advance(ctx);
            out->bit = (uint32_t)bt->i64;
            out->has_bit = true;
        }
    }
    return true;
}

static uint32_t address_unit_size(const st_address_t *addr)
{
    switch (addr->size) {
    case 'X': return 1U;
    case 'B': return 1U;
    case 'W': return 2U;
    case 'D': return 4U;
    default:  return 8U;
    }
}

/* ------------------------------------------------------------------ */
/* VAR blocks                                                          */
/* ------------------------------------------------------------------ */

typedef enum {
    ST_INIT_TO_INIT_POU,  /* globals / program statics */
    ST_INIT_PER_CALL,     /* function locals: list provided by caller */
    ST_INIT_RECORD        /* FB members: record for instantiation */
} st_init_mode_t;

static int parse_var_block(st_ctx_t *ctx, st_scope_t *scope,
                           st_var_class_t vclass, bool inst_rel,
                           st_init_mode_t init_mode,
                           ir_stmt_t **entry_list, uint32_t *entry_count)
{
    bool is_constant = false;
    bool is_retain = false;

    for (;;) {
        if (accept_kw(ctx, "CONSTANT")) { is_constant = true; continue; }
        if (accept_kw(ctx, "RETAIN")) { is_retain = true; continue; }
        if (accept_kw(ctx, "NON_RETAIN")) { is_retain = false; continue; }
        break;
    }

    while (!at_kw(ctx, "END_VAR")) {
        char names[8][64];
        uint32_t lines[8];
        int name_count = 0;
        st_address_t addr;
        bool has_addr = false;
        st_typeref_t tref;
        int n;

        if (peek(ctx)->kind == ST_TOK_EOF) {
            st_err(ctx, "Unexpected end of file in VAR block");
            return -1;
        }
        if (peek(ctx)->kind != ST_TOK_IDENT || is_keyword(peek(ctx)->text)) {
            st_err(ctx, "Expected variable name, found '%s'", peek(ctx)->text);
            return -1;
        }
        for (;;) {
            if (name_count >= 8) {
                st_err(ctx, "Too many names in one declaration");
                return -1;
            }
            strncpy(names[name_count], peek(ctx)->text, 63);
            names[name_count][63] = '\0';
            lines[name_count] = cur_line(ctx) + ctx->line_base;
            name_count++;
            advance(ctx);
            if (accept_sym(ctx, ",")) {
                if (peek(ctx)->kind != ST_TOK_IDENT) {
                    st_err(ctx, "Expected variable name");
                    return -1;
                }
                continue;
            }
            break;
        }

        if (accept_kw(ctx, "AT")) {
            if (name_count != 1) {
                st_err(ctx, "AT requires a single variable");
                return -1;
            }
            if (!parse_direct_address(ctx, &addr)) {
                return -1;
            }
            has_addr = true;
            if (inst_rel) {
                st_err(ctx, "Direct addresses are not allowed in FB members");
                return -1;
            }
        }

        if (!expect_sym(ctx, ":")) return -1;
        if (!parse_type_ref(ctx, &tref)) return -1;

        for (n = 0; n < name_count; n++) {
            st_var_t *v = scope_add(ctx, scope, names[n]);
            if (!v) return -1;
            v->vclass = vclass;
            v->constant = is_constant;
            v->retain = is_retain;
            v->inst_rel = inst_rel;
            v->line = lines[n];

            if (tref.native_fb >= 0) {
                v->native_fb = tref.native_fb;
                v->type = NULL;
                if (inst_rel) {
                    /* slot member holding the arena offset */
                    ctx->cur_pou->instance_size =
                        align_up(ctx->cur_pou->instance_size, 4U);
                    v->slot_member = ctx->cur_pou->instance_size;
                    ctx->cur_pou->instance_size += 4U;
                } else {
                    v->native_off = alloc_native_fb_instance(
                        ctx, (mplc_native_fb_t)tref.native_fb);
                }
                continue;
            }

            v->type = tref.type;
            if (!v->type) return -1;

            if (has_addr) {
                mplc_type_t eff = type_effective(v->type);
                if (addr.area == 'M') {
                    uint32_t byte_off;
                    if (!ctx->m_region_used) {
                        ctx->m_region_base = alloc_data(ctx, ST_M_REGION_SIZE, 8U);
                        ctx->m_region_used = true;
                    }
                    byte_off = addr.index * address_unit_size(&addr);
                    if (byte_off + mplc_type_mem_size(eff) > ST_M_REGION_SIZE) {
                        st_err(ctx, "%%M address out of range (max %u bytes)",
                               ST_M_REGION_SIZE);
                        return -1;
                    }
                    v->offset = ctx->m_region_base + byte_off;
                    if (addr.size == 'X') {
                        if (eff != MPLC_TYPE_BOOL) {
                            st_err(ctx, "%%MX requires BOOL");
                            return -1;
                        }
                        v->is_bit = true;
                        v->bit = (uint8_t)(addr.has_bit ? addr.bit : 0U);
                    }
                } else {
                    uint16_t channel = (uint16_t)addr.index;
                    if (addr.size == 'X' && addr.has_bit && addr.bit != 0U) {
                        channel = (uint16_t)(addr.index * 8U + addr.bit);
                    }
                    if (addr.size == 'X' && eff != MPLC_TYPE_BOOL) {
                        st_err(ctx, "%%%cX requires BOOL", addr.area);
                        return -1;
                    }
                    v->dir = addr.area == 'I' ? MPLC_IO_IN : MPLC_IO_OUT;
                    v->offset = alloc_data(ctx, v->type->size, v->type->align);
                    v->channel = channel;
                    v->io_slot = register_io_entry(ctx, v->name, eff, v->dir,
                                                   channel, v->offset);
                }
            } else if (v->type->kind == ST_TYPE_FB) {
                if (inst_rel) {
                    ctx->cur_pou->instance_size = align_up(
                        ctx->cur_pou->instance_size,
                        ctx->pous[v->type->pou_index].instance_align);
                    v->offset = ctx->cur_pou->instance_size;
                    ctx->cur_pou->instance_size +=
                        ctx->pous[v->type->pou_index].instance_size;
                } else {
                    st_pou_info_t *fbi = &ctx->pous[v->type->pou_index];
                    v->offset = alloc_data(ctx, fbi->instance_size,
                                           fbi->instance_align);
                    instantiate_fb(ctx, fbi, v->offset);
                }
            } else if (inst_rel) {
                ctx->cur_pou->instance_size =
                    align_up(ctx->cur_pou->instance_size, v->type->align);
                v->offset = ctx->cur_pou->instance_size;
                ctx->cur_pou->instance_size += v->type->size;
            } else {
                v->offset = alloc_data(ctx, v->type->size, v->type->align);
            }

            if (is_retain && !inst_rel && v->type) {
                ir_module_add_retain_range(ctx->mod, v->offset, v->type->size);
            }
        }

        /* Initializer */
        if (accept_sym(ctx, ":=")) {
            if (tref.native_fb >= 0) {
                st_err(ctx, "Function block instances cannot have initializers");
                return -1;
            }
            /* Apply the same initializer to every declared name. */
            {
                uint32_t save = ctx->pos;
                for (n = 0; n < name_count; n++) {
                    st_var_t *v = scope_find(scope, names[n]);
                    st_val_t cv;
                    bool have_cv = false;
                    ctx->pos = save;
                    if (!v || !v->type) return -1;
                    if (init_mode == ST_INIT_RECORD) {
                        if (!type_is_scalar(v->type) || type_is_string(v->type)) {
                            st_err(ctx, "This initializer is not supported for FB members");
                            return -1;
                        }
                        if (!parse_initializer(ctx, v->type, 0, NULL, NULL, &cv)) {
                            return -1;
                        }
                        if (!cv.is_const) {
                            st_err(ctx, "Constant initializer required");
                            return -1;
                        }
                        cv = coerce_val(ctx, cv, type_effective(v->type));
                        v->has_const_val = true;
                        v->const_i64 = cv.ci;
                        v->const_r64 = cv.cr;
                        have_cv = true;
                    } else if (init_mode == ST_INIT_PER_CALL) {
                        if (!parse_initializer(ctx, v->type, v->offset,
                                               entry_list, entry_count, &cv)) {
                            return -1;
                        }
                        have_cv = cv.is_const;
                    } else {
                        if (!parse_initializer(ctx, v->type, v->offset,
                                               &ctx->init_stmts, &ctx->init_count,
                                               &cv)) {
                            return -1;
                        }
                        have_cv = cv.is_const;
                    }
                    if (is_constant) {
                        if (!have_cv || !cv.is_const) {
                            st_err(ctx, "CONSTANT requires a constant initializer");
                            return -1;
                        }
                        cv = coerce_val(ctx, cv, type_effective(v->type));
                        v->has_const_val = true;
                        v->const_i64 = cv.ci;
                        v->const_r64 = cv.cr;
                    }
                }
            }
        } else if (is_constant) {
            st_err(ctx, "CONSTANT variable requires an initializer");
            return -1;
        } else {
            /* Default initializers: enums start at their first value. */
            for (n = 0; n < name_count; n++) {
                st_var_t *v = scope_find(scope, names[n]);
                if (v && v->type && v->type->kind == ST_TYPE_ENUM &&
                    v->type->range_lo != 0) {
                    if (init_mode == ST_INIT_RECORD) {
                        v->has_const_val = true;
                        v->const_i64 = v->type->range_lo;
                    } else if (init_mode == ST_INIT_TO_INIT_POU) {
                        emit_abs_scalar_init(ctx, v->offset, v->type,
                                             val_const_int(ctx, v->type->range_lo,
                                                           MPLC_TYPE_DINT),
                                             &ctx->init_stmts, &ctx->init_count);
                    } else if (entry_list) {
                        emit_abs_scalar_init(ctx, v->offset, v->type,
                                             val_const_int(ctx, v->type->range_lo,
                                                           MPLC_TYPE_DINT),
                                             entry_list, entry_count);
                    }
                }
            }
        }

        if (!expect_sym(ctx, ";")) return -1;
    }
    return expect_kw(ctx, "END_VAR") ? 0 : -1;
}

/* Parse VAR_EXTERNAL block: names must match globals. */
static int parse_var_external(st_ctx_t *ctx)
{
    while (!at_kw(ctx, "END_VAR")) {
        const st_token_t *t = peek(ctx);
        if (t->kind == ST_TOK_EOF) {
            st_err(ctx, "Unexpected end of file in VAR_EXTERNAL");
            return -1;
        }
        if (t->kind == ST_TOK_IDENT && !is_keyword(t->text)) {
            if (!scope_find(&ctx->global_scope, t->text)) {
                st_err(ctx, "VAR_EXTERNAL '%s' has no matching global", t->text);
                return -1;
            }
        }
        advance(ctx);
    }
    return expect_kw(ctx, "END_VAR") ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* TYPE ... END_TYPE                                                   */
/* ------------------------------------------------------------------ */

static int parse_type_section(st_ctx_t *ctx)
{
    while (!at_kw(ctx, "END_TYPE")) {
        char name[64];
        const st_token_t *t = peek(ctx);
        if (t->kind == ST_TOK_EOF) {
            st_err(ctx, "Unexpected end of file in TYPE section");
            return -1;
        }
        if (t->kind != ST_TOK_IDENT || is_keyword(t->text)) {
            st_err(ctx, "Expected type name");
            return -1;
        }
        strncpy(name, t->text, sizeof(name) - 1U);
        name[sizeof(name) - 1U] = '\0';
        if (type_find(ctx, name) || pou_lookup(ctx, name)) {
            st_err(ctx, "Type name '%s' already defined", name);
            return -1;
        }
        advance(ctx);
        if (!expect_sym(ctx, ":")) return -1;

        /* Enumeration: '(' A [, B := n, ...] ')' */
        if (at_sym(ctx, "(")) {
            st_type_t *et = type_new(ctx);
            int64_t next_val = 0;
            bool first = true;
            if (!et) return -1;
            strncpy(et->name, name, sizeof(et->name) - 1U);
            et->kind = ST_TYPE_ENUM;
            et->elem = MPLC_TYPE_DINT;
            et->size = 4U;
            et->align = 4U;
            advance(ctx);
            for (;;) {
                const st_token_t *vt = peek(ctx);
                if (vt->kind != ST_TOK_IDENT) {
                    st_err(ctx, "Expected enumeration value name");
                    return -1;
                }
                advance(ctx);
                if (accept_sym(ctx, ":=")) {
                    if (!parse_const_i64(ctx, &next_val)) return -1;
                }
                if (ctx->enum_val_count >= ST_MAX_ENUM_VALUES) {
                    st_err(ctx, "Too many enumeration values");
                    return -1;
                }
                strncpy(ctx->enum_vals[ctx->enum_val_count].name, vt->text, 63);
                ctx->enum_vals[ctx->enum_val_count].type = et;
                ctx->enum_vals[ctx->enum_val_count].value = next_val;
                ctx->enum_val_count++;
                if (first) {
                    et->range_lo = next_val; /* default initial value */
                    first = false;
                }
                next_val++;
                if (accept_sym(ctx, ",")) continue;
                break;
            }
            if (!expect_sym(ctx, ")")) return -1;
            /* optional default: ':=' value (ignored beyond first) */
            if (accept_sym(ctx, ":=")) {
                const st_token_t *dv = peek(ctx);
                if (dv->kind == ST_TOK_IDENT) {
                    uint32_t i;
                    for (i = 0; i < ctx->enum_val_count; i++) {
                        if (ctx->enum_vals[i].type == et &&
                            strcasecmp(ctx->enum_vals[i].name, dv->text) == 0) {
                            et->range_lo = ctx->enum_vals[i].value;
                            break;
                        }
                    }
                    advance(ctx);
                } else {
                    st_err(ctx, "Expected enumeration value after ':='");
                    return -1;
                }
            }
            if (!expect_sym(ctx, ";")) return -1;
            continue;
        }

        /* Structure */
        if (accept_kw(ctx, "STRUCT")) {
            st_type_t *stype = type_new(ctx);
            uint32_t size = 0U;
            uint32_t align = 1U;
            if (!stype) return -1;
            strncpy(stype->name, name, sizeof(stype->name) - 1U);
            stype->kind = ST_TYPE_STRUCT;
            while (!at_kw(ctx, "END_STRUCT")) {
                char fname[64];
                st_typeref_t ftr;
                const st_token_t *ft = peek(ctx);
                if (ft->kind == ST_TOK_EOF) {
                    st_err(ctx, "Unexpected end of file in STRUCT");
                    return -1;
                }
                if (ft->kind != ST_TOK_IDENT || is_keyword(ft->text)) {
                    st_err(ctx, "Expected field name");
                    return -1;
                }
                strncpy(fname, ft->text, sizeof(fname) - 1U);
                fname[sizeof(fname) - 1U] = '\0';
                advance(ctx);
                if (!expect_sym(ctx, ":")) return -1;
                if (!parse_type_ref(ctx, &ftr)) return -1;
                if (ftr.native_fb >= 0 || !ftr.type) {
                    st_err(ctx, "Invalid field type");
                    return -1;
                }
                if (stype->field_count >= ST_MAX_FIELDS) {
                    st_err(ctx, "Too many structure fields");
                    return -1;
                }
                size = align_up(size, ftr.type->align);
                strncpy(stype->fields[stype->field_count].name, fname, 63);
                stype->fields[stype->field_count].type = ftr.type;
                stype->fields[stype->field_count].offset = size;
                stype->field_count++;
                size += ftr.type->size;
                if (ftr.type->align > align) {
                    align = ftr.type->align;
                }
                /* field initializers within TYPE are not applied */
                if (accept_sym(ctx, ":=")) {
                    st_val_t dummy = parse_expr_val(ctx);
                    (void)dummy;
                    diag_emit(ctx->diag, DIAG_WARNING, ctx->file, cur_line(ctx),
                              "STRUCT field default initializers are ignored");
                }
                if (!expect_sym(ctx, ";")) return -1;
            }
            if (!expect_kw(ctx, "END_STRUCT")) return -1;
            stype->size = align_up(size, align);
            stype->align = align;
            if (!expect_sym(ctx, ";")) return -1;
            continue;
        }

        /* Array type */
        if (accept_kw(ctx, "ARRAY")) {
            st_type_t *at = parse_array_type(ctx);
            if (!at) return -1;
            strncpy(at->name, name, sizeof(at->name) - 1U);
            if (accept_sym(ctx, ":=")) {
                st_err(ctx, "TYPE-level array initializers are not supported");
                return -1;
            }
            if (!expect_sym(ctx, ";")) return -1;
            continue;
        }

        /* Subrange or alias */
        {
            st_typeref_t base;
            if (!parse_type_ref(ctx, &base)) return -1;
            if (base.native_fb >= 0 || !base.type) {
                st_err(ctx, "Invalid base type");
                return -1;
            }
            if (at_sym(ctx, "(")) {
                /* subrange: base '(' lo .. hi ')' */
                st_type_t *rt;
                int64_t lo, hi;
                advance(ctx);
                if (!parse_const_i64(ctx, &lo)) return -1;
                if (!expect_sym(ctx, "..")) return -1;
                if (!parse_const_i64(ctx, &hi)) return -1;
                if (!expect_sym(ctx, ")")) return -1;
                if (!type_is_any_int(type_effective(base.type))) {
                    st_err(ctx, "Subrange base must be an integer type");
                    return -1;
                }
                rt = type_new(ctx);
                if (!rt) return -1;
                strncpy(rt->name, name, sizeof(rt->name) - 1U);
                rt->kind = ST_TYPE_SUBRANGE;
                rt->elem = type_effective(base.type);
                rt->size = base.type->size;
                rt->align = base.type->align;
                rt->range_lo = lo;
                rt->range_hi = hi;
            } else {
                /* alias */
                st_type_t *alias = type_new(ctx);
                if (!alias) return -1;
                *alias = *base.type;
                strncpy(alias->name, name, sizeof(alias->name) - 1U);
            }
            if (accept_sym(ctx, ":=")) {
                st_val_t dummy = parse_expr_val(ctx);
                (void)dummy;
            }
            if (!expect_sym(ctx, ";")) return -1;
        }
    }
    return expect_kw(ctx, "END_TYPE") ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* POU parsing                                                         */
/* ------------------------------------------------------------------ */

static int parse_pou(st_ctx_t *ctx, ir_pou_kind_t kind)
{
    char name[64];
    st_pou_info_t *info;
    ir_pou_t pou;
    ir_stmt_t *entry_stmts = NULL;
    uint32_t entry_count = 0;
    const char *end_kw = kind == IR_POU_PROGRAM ? "END_PROGRAM"
                          : kind == IR_POU_FUNCTION ? "END_FUNCTION"
                                                    : "END_FUNCTION_BLOCK";

    if (peek(ctx)->kind != ST_TOK_IDENT || is_keyword(peek(ctx)->text)) {
        st_err(ctx, "Expected POU name");
        return -1;
    }
    strncpy(name, peek(ctx)->text, sizeof(name) - 1U);
    name[sizeof(name) - 1U] = '\0';
    advance(ctx);

    if (pou_lookup(ctx, name) || type_find(ctx, name) || natfb_lookup(name)) {
        st_err(ctx, "POU name '%s' already defined", name);
        return -1;
    }
    if (ctx->pou_count >= ST_MAX_POUS) {
        st_err(ctx, "Too many POUs");
        return -1;
    }
    info = &ctx->pous[ctx->pou_count++];
    memset(info, 0, sizeof(*info));
    strncpy(info->name, name, sizeof(info->name) - 1U);
    info->kind = kind;
    info->pou_id = (uint16_t)(ctx->pou_count); /* 1-based, stable */
    info->instance_align = 8U;

    ctx->cur_pou = info;
    ctx->in_fb_body = kind == IR_POU_FUNCTION_BLOCK;

    if (kind == IR_POU_FUNCTION) {
        st_typeref_t rt;
        if (!expect_sym(ctx, ":")) return -1;
        if (!parse_type_ref(ctx, &rt)) return -1;
        if (rt.native_fb >= 0 || !rt.type || !type_is_scalar(rt.type)) {
            st_err(ctx, "Function result must be an elementary type");
            return -1;
        }
        info->return_type = rt.type;
        /* result variable named after the function */
        {
            st_var_t *rv = scope_add(ctx, &info->scope, name);
            if (!rv) return -1;
            rv->type = rt.type;
            rv->vclass = ST_VC_LOCAL;
            rv->offset = alloc_data(ctx, rt.type->size, rt.type->align);
            info->result_offset = rv->offset;
        }
    }

    if (kind == IR_POU_FUNCTION_BLOCK) {
        /* register the FB as a usable type */
        st_type_t *fbt = type_new(ctx);
        if (!fbt) return -1;
        strncpy(fbt->name, name, sizeof(fbt->name) - 1U);
        fbt->kind = ST_TYPE_FB;
        fbt->pou_index = (int)(ctx->pou_count - 1U);
    }

    /* Declaration blocks */
    for (;;) {
        bool inst_rel = kind == IR_POU_FUNCTION_BLOCK;
        st_init_mode_t mode = kind == IR_POU_FUNCTION ? ST_INIT_PER_CALL
                              : kind == IR_POU_FUNCTION_BLOCK ? ST_INIT_RECORD
                                                              : ST_INIT_TO_INIT_POU;
        if (accept_kw(ctx, "VAR_INPUT")) {
            if (parse_var_block(ctx, &info->scope, ST_VC_INPUT, inst_rel, mode,
                                &entry_stmts, &entry_count) != 0) return -1;
        } else if (accept_kw(ctx, "VAR_OUTPUT")) {
            if (parse_var_block(ctx, &info->scope, ST_VC_OUTPUT, inst_rel, mode,
                                &entry_stmts, &entry_count) != 0) return -1;
        } else if (accept_kw(ctx, "VAR_IN_OUT")) {
            if (parse_var_block(ctx, &info->scope, ST_VC_INOUT, inst_rel, mode,
                                &entry_stmts, &entry_count) != 0) return -1;
        } else if (accept_kw(ctx, "VAR_TEMP")) {
            if (parse_var_block(ctx, &info->scope, ST_VC_TEMP, inst_rel, mode,
                                &entry_stmts, &entry_count) != 0) return -1;
        } else if (accept_kw(ctx, "VAR_EXTERNAL")) {
            if (parse_var_external(ctx) != 0) return -1;
        } else if (accept_kw(ctx, "VAR")) {
            if (parse_var_block(ctx, &info->scope, ST_VC_LOCAL, inst_rel, mode,
                                &entry_stmts, &entry_count) != 0) return -1;
        } else {
            break;
        }
    }

    /* Per-call zero/temp initialization */
    memset(&pou, 0, sizeof(pou));
    strncpy(pou.name, name, sizeof(pou.name) - 1U);
    pou.kind = kind;
    pou.pou_id = info->pou_id;
    pou.return_type = info->return_type ? type_effective(info->return_type)
                                        : MPLC_TYPE_BOOL;

    if (kind == IR_POU_FUNCTION) {
        /* function locals re-initialize on every invocation */
        uint32_t i;
        for (i = 0; i < entry_count; i++) {
            append_stmt(&pou.stmts, &pou.stmt_count, &entry_stmts[i]);
        }
        free(entry_stmts);
        for (i = 0; i < info->scope.count; i++) {
            st_var_t *v = &info->scope.vars[i];
            if ((v->vclass == ST_VC_LOCAL || v->vclass == ST_VC_TEMP) &&
                !v->has_const_val && v->type && type_is_scalar(v->type) &&
                !type_is_string(v->type) &&
                strcasecmp(v->name, name) != 0) {
                ir_stmt_t st;
                mplc_type_t eff = type_effective(v->type);
                memset(&st, 0, sizeof(st));
                st.kind = IR_STMT_ASSIGN;
                st.u.assign.target = ir_expr_var(v->offset, eff);
                if (type_is_real(eff)) {
                    st.u.assign.value = ir_expr_literal_r64(0.0, eff);
                } else if (mplc_type_class(eff) == MPLC_CLASS_I64) {
                    st.u.assign.value = ir_expr_literal_i64(0, eff);
                } else if (eff == MPLC_TYPE_BOOL) {
                    st.u.assign.value = ir_expr_literal_bool(false);
                } else {
                    st.u.assign.value = ir_expr_literal_typed_i32(0, eff);
                }
                append_stmt(&pou.stmts, &pou.stmt_count, &st);
            }
        }
    } else if (kind == IR_POU_FUNCTION_BLOCK) {
        /* TEMP members re-initialize on every invocation */
        uint32_t i;
        for (i = 0; i < info->scope.count; i++) {
            st_var_t *v = &info->scope.vars[i];
            if (v->vclass == ST_VC_TEMP && v->type && type_is_scalar(v->type) &&
                !type_is_string(v->type)) {
                ir_stmt_t st;
                mplc_type_t eff = type_effective(v->type);
                memset(&st, 0, sizeof(st));
                st.kind = IR_STMT_ASSIGN;
                st.u.assign.target = ir_expr_inst_var(v->offset, eff);
                if (type_is_real(eff)) {
                    st.u.assign.value = ir_expr_literal_r64(
                        v->has_const_val ? v->const_r64 : 0.0, eff);
                } else if (mplc_type_class(eff) == MPLC_CLASS_I64) {
                    st.u.assign.value = ir_expr_literal_i64(
                        v->has_const_val ? v->const_i64 : 0, eff);
                } else if (eff == MPLC_TYPE_BOOL) {
                    st.u.assign.value = ir_expr_literal_bool(
                        v->has_const_val && v->const_i64 != 0);
                } else {
                    st.u.assign.value = ir_expr_literal_typed_i32(
                        v->has_const_val ? (int32_t)v->const_i64 : 0, eff);
                }
                append_stmt(&pou.stmts, &pou.stmt_count, &st);
            }
        }
    }

    /* Body */
    {
        const char *terms[1];
        terms[0] = end_kw;
        if (parse_stmt_block(ctx, &pou.stmts, &pou.stmt_count, terms, 1) != 0) {
            return -1;
        }
    }
    if (!expect_kw(ctx, end_kw)) return -1;

    if (kind == IR_POU_FUNCTION_BLOCK && info->instance_size == 0U) {
        info->instance_size = 4U; /* keep instances non-empty */
    }
    pou.instance_size = info->instance_size;

    info->parsed = true;
    ctx->cur_pou = NULL;
    ctx->in_fb_body = false;

    return ir_module_add_pou(ctx->mod, &pou);
}

/* ------------------------------------------------------------------ */
/* Entry points                                                        */
/* ------------------------------------------------------------------ */

/* ---- names for the manifest ---- */

static void describe_scope(st_ctx_t *ctx, const char *scope_name, const char *prefix,
                           const st_scope_t *scope, bool in_instance, uint32_t base)
{
    uint32_t i;
    for (i = 0; i < scope->count; i++) {
        const st_var_t *v = &scope->vars[i];
        ir_symbol_t s;
        memset(&s, 0, sizeof(s));
        snprintf(s.scope, sizeof(s.scope), "%s", scope_name);
        if (snprintf(s.name, sizeof(s.name), "%s%s", prefix, v->name) >= (int)sizeof(s.name)) {
            continue; /* never record a truncated, possibly ambiguous name */
        }
        s.line = v->line;
        s.bit = v->is_bit ? (int)v->bit : -1;
        s.direction = v->dir;
        s.channel = v->channel;
        s.storage = v->inst_rel && !in_instance ? IR_SYM_INSTANCE : IR_SYM_DATA;
        if (v->native_fb >= 0) {
            const st_natfb_desc_t *d = natfb_by_type((mplc_native_fb_t)v->native_fb);
            if (v->inst_rel) {
                continue; /* its arena offset is only known at run time */
            }
            s.storage = IR_SYM_NATIVE_FB;
            s.offset = (uint32_t)v->native_off;
            s.size = mplc_stdlib_instance_size((mplc_native_fb_t)v->native_fb);
            snprintf(s.type_name, sizeof(s.type_name), "%s", d ? d->name : "FB");
        } else if (v->type) {
            s.offset = base + v->offset;
            s.size = v->type->size;
            s.scalar = type_is_scalar(v->type) && !type_is_string(v->type);
            if (s.scalar) {
                s.type = type_effective(v->type);
            }
            snprintf(s.type_name, sizeof(s.type_name), "%s",
                     v->type->name[0] ? v->type->name
                     : v->type->kind == ST_TYPE_ARRAY ? "ARRAY"
                     : type_is_string(v->type) ? "STRING" : "");
            if (v->type->kind == ST_TYPE_FB && s.storage == IR_SYM_DATA) {
                const st_pou_info_t *fb = &ctx->pous[v->type->pou_index];
                char inner[192];
                s.size = fb->instance_size;
                if (snprintf(inner, sizeof(inner), "%s.", s.name) < (int)sizeof(inner)) {
                    describe_scope(ctx, scope_name, inner, &fb->scope, true, s.offset);
                }
            }
        }
        ir_module_add_symbol(ctx->mod, &s);
    }
}

int st_parse_source(const char *source, const char *filename, ir_module_t *mod,
                    sym_table_t *globals, diag_ctx_t *diag)
{
    st_ctx_t *ctx;
    int rc = 0;

    ctx = (st_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) {
        diag_emit(diag, DIAG_ERROR, filename, 0, "Out of memory");
        return -1;
    }
    ctx->file = filename ? filename : "<st>";
    ctx->diag = diag;
    ctx->mod = mod;
    ctx->globals = globals;
    ctx->line_base = ir_get_loc().line > 0U ? ir_get_loc().line - 1U : 0U;

    if (st_lex(source, ctx->file, &ctx->toks, diag) != 0) {
        st_token_list_free(&ctx->toks);
        free(ctx);
        return -1;
    }

    while (peek(ctx)->kind != ST_TOK_EOF && !ctx->error) {
        if (accept_kw(ctx, "TYPE")) {
            if (parse_type_section(ctx) != 0) { rc = -1; break; }
        } else if (accept_kw(ctx, "VAR_GLOBAL")) {
            if (parse_var_block(ctx, &ctx->global_scope, ST_VC_GLOBAL, false,
                                ST_INIT_TO_INIT_POU, NULL, NULL) != 0) {
                rc = -1;
                break;
            }
        } else if (at_kw(ctx, "VAR")) {
            advance(ctx);
            if (parse_var_block(ctx, &ctx->global_scope, ST_VC_GLOBAL, false,
                                ST_INIT_TO_INIT_POU, NULL, NULL) != 0) {
                rc = -1;
                break;
            }
        } else if (accept_kw(ctx, "PROGRAM")) {
            if (parse_pou(ctx, IR_POU_PROGRAM) != 0) { rc = -1; break; }
        } else if (accept_kw(ctx, "FUNCTION_BLOCK")) {
            if (parse_pou(ctx, IR_POU_FUNCTION_BLOCK) != 0) { rc = -1; break; }
        } else if (accept_kw(ctx, "FUNCTION")) {
            if (parse_pou(ctx, IR_POU_FUNCTION) != 0) { rc = -1; break; }
        } else {
            st_err(ctx, "Expected TYPE, VAR_GLOBAL, PROGRAM, FUNCTION or "
                        "FUNCTION_BLOCK, found '%s'", peek(ctx)->text);
            rc = -1;
            break;
        }
    }

    if (rc == 0 && !ctx->error && ctx->init_count > 0U) {
        ir_pou_t init_pou;
        memset(&init_pou, 0, sizeof(init_pou));
        strncpy(init_pou.name, "__INIT", sizeof(init_pou.name) - 1U);
        init_pou.kind = IR_POU_PROGRAM;
        init_pou.flags = MPLC_POU_FLAG_INIT;
        init_pou.pou_id = (uint16_t)(ctx->pou_count + 1U);
        init_pou.stmts = ctx->init_stmts;
        init_pou.stmt_count = ctx->init_count;
        ir_module_add_pou(ctx->mod, &init_pou);
        ctx->init_stmts = NULL;
        ctx->init_count = 0;
    }

    if (ctx->error) {
        rc = -1;
    }
    if (rc == 0) {
        uint32_t i;
        describe_scope(ctx, "", "", &ctx->global_scope, false, 0U);
        for (i = 0; i < ctx->pou_count; i++) {
            describe_scope(ctx, ctx->pous[i].name, "", &ctx->pous[i].scope, false, 0U);
        }
    }
    ir_set_loc(0U, 0);
    st_token_list_free(&ctx->toks);
    free(ctx);
    return diag->error_count > 0U ? -1 : rc;
}

int st_parse_file(const char *path, ir_module_t *mod, sym_table_t *globals, diag_ctx_t *diag)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    int rc;
    if (!f) {
        diag_emit(diag, DIAG_ERROR, path, 0, "Cannot open file");
        return -1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    rewind(f);
    buf = (char *)malloc((size_t)sz + 1U);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        diag_emit(diag, DIAG_ERROR, path, 0, "Cannot read file");
        return -1;
    }
    buf[sz] = '\0';
    fclose(f);
    rc = st_parse_source(buf, path, mod, globals, diag);
    free(buf);
    return rc;
}
