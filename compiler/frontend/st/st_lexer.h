/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_ST_LEXER_H
#define MPLC_ST_LEXER_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../../common/diag.h"

typedef enum {
    ST_TOK_EOF = 0,
    ST_TOK_IDENT,      /* identifier or keyword (case-insensitive) */
    ST_TOK_INT_LIT,    /* integer literal (any base), value in i64 */
    ST_TOK_REAL_LIT,   /* real literal, value in r64 */
    ST_TOK_STRING_LIT, /* 'xxx' or "xxx" with $-escapes, bytes in text */
    ST_TOK_TIME_LIT,   /* T#... duration, milliseconds in i64 */
    ST_TOK_DATE_LIT,   /* D#yyyy-mm-dd, ms since epoch in i64 */
    ST_TOK_TOD_LIT,    /* TOD#hh:mm:ss.ms, ms since midnight in i64 */
    ST_TOK_DT_LIT,     /* DT#yyyy-mm-dd-hh:mm:ss, ms since epoch in i64 */
    ST_TOK_SYMBOL      /* punctuation / operator, text holds symbol */
} st_tok_kind_t;

#ifndef MPLC_ST_TOKEN_TEXT_MAX
#define MPLC_ST_TOKEN_TEXT_MAX 256
#endif

typedef struct {
    st_tok_kind_t kind;
    char          text[MPLC_ST_TOKEN_TEXT_MAX];
    uint32_t      text_len;
    int64_t       i64;
    double        r64;
    uint32_t      line;
} st_token_t;

typedef struct {
    st_token_t *toks;
    uint32_t    count;
    uint32_t    capacity;
} st_token_list_t;

/* Tokenize the whole source. Returns 0 on success. */
int st_lex(const char *source, const char *filename, st_token_list_t *out,
           diag_ctx_t *diag);
void st_token_list_free(st_token_list_t *list);

#endif
