/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "st_lexer.h"
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

typedef struct {
    const char *src;
    const char *start;
    const char *file;
    uint32_t    line;
    diag_ctx_t *diag;
} lex_ctx_t;

static int list_push(st_token_list_t *list, const st_token_t *tok)
{
    if (list->count >= list->capacity) {
        uint32_t nc = list->capacity ? list->capacity * 2U : 128U;
        st_token_t *nt = (st_token_t *)realloc(list->toks, nc * sizeof(*nt));
        if (!nt) return -1;
        list->toks = nt;
        list->capacity = nc;
    }
    list->toks[list->count++] = *tok;
    return 0;
}

static void skip_ws(lex_ctx_t *ctx)
{
    while (*ctx->src) {
        if (*ctx->src == '\n') {
            ctx->line++;
            ctx->src++;
        } else if (isspace((unsigned char)*ctx->src)) {
            ctx->src++;
        } else if (ctx->src[0] == '/' && ctx->src[1] == '/') {
            while (*ctx->src && *ctx->src != '\n') ctx->src++;
        } else if (*ctx->src == '#' &&
                   (ctx->src == ctx->start ||
                    isspace((unsigned char)ctx->src[-1]) ||
                    ctx->src[-1] == ';')) {
            /* '#' line comments only when not part of a typed literal */
            while (*ctx->src && *ctx->src != '\n') ctx->src++;
        } else if (ctx->src[0] == '(' && ctx->src[1] == '*') {
            ctx->src += 2;
            while (*ctx->src && !(ctx->src[0] == '*' && ctx->src[1] == ')')) {
                if (*ctx->src == '\n') ctx->line++;
                ctx->src++;
            }
            if (*ctx->src) ctx->src += 2;
        } else {
            break;
        }
    }
}

static bool ident_char(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* Parse digits in given base, skipping '_' separators. */
static int64_t read_based_digits(lex_ctx_t *ctx, int base, bool *ok)
{
    uint64_t v = 0U;
    bool any = false;
    *ok = true;
    for (;;) {
        char c = *ctx->src;
        int d;
        if (c == '_') {
            ctx->src++;
            continue;
        }
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = 10 + (c - 'a');
        } else if (c >= 'A' && c <= 'F') {
            d = 10 + (c - 'A');
        } else {
            break;
        }
        if (d >= base) {
            break;
        }
        v = v * (uint64_t)base + (uint64_t)d;
        any = true;
        ctx->src++;
    }
    if (!any) {
        *ok = false;
    }
    return (int64_t)v;
}

/* Duration literal after 'T#' / 'TIME#': e.g. 1d2h3m4s5ms, 1.5s, 500ms. */
static int lex_duration(lex_ctx_t *ctx, st_token_t *tok)
{
    double total_ms = 0.0;
    bool negative = false;
    bool any = false;

    if (*ctx->src == '-') {
        negative = true;
        ctx->src++;
    }
    while (isdigit((unsigned char)*ctx->src)) {
        double num;
        char *endp = NULL;
        num = strtod(ctx->src, &endp);
        if (endp == ctx->src) {
            break;
        }
        ctx->src = endp;
        if (*ctx->src == '_') ctx->src++;
        if ((ctx->src[0] == 'm' || ctx->src[0] == 'M') &&
            (ctx->src[1] == 's' || ctx->src[1] == 'S')) {
            total_ms += num;
            ctx->src += 2;
        } else if ((ctx->src[0] == 'u' || ctx->src[0] == 'U') &&
                   (ctx->src[1] == 's' || ctx->src[1] == 'S')) {
            total_ms += num / 1000.0;
            ctx->src += 2;
        } else if ((ctx->src[0] == 'n' || ctx->src[0] == 'N') &&
                   (ctx->src[1] == 's' || ctx->src[1] == 'S')) {
            total_ms += num / 1000000.0;
            ctx->src += 2;
        } else if (*ctx->src == 'd' || *ctx->src == 'D') {
            total_ms += num * 86400000.0;
            ctx->src++;
        } else if (*ctx->src == 'h' || *ctx->src == 'H') {
            total_ms += num * 3600000.0;
            ctx->src++;
        } else if (*ctx->src == 'm' || *ctx->src == 'M') {
            total_ms += num * 60000.0;
            ctx->src++;
        } else if (*ctx->src == 's' || *ctx->src == 'S') {
            total_ms += num * 1000.0;
            ctx->src++;
        } else {
            /* bare number: milliseconds */
            total_ms += num;
        }
        any = true;
        if (*ctx->src == '_') ctx->src++;
    }
    if (!any) {
        diag_emit(ctx->diag, DIAG_ERROR, ctx->file, ctx->line, "Invalid duration literal");
        return -1;
    }
    tok->kind = ST_TOK_TIME_LIT;
    tok->i64 = (int64_t)(negative ? -total_ms : total_ms);
    return 0;
}

static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    {
        int64_t era = (y >= 0 ? y : y - 399) / 400;
        int64_t yoe = y - era * 400;
        int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
        int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        return era * 146097 + doe - 719468;
    }
}

static int lex_date_part(lex_ctx_t *ctx, int64_t *out_ms)
{
    int64_t y, m, d;
    char *endp = NULL;
    y = strtol(ctx->src, &endp, 10);
    if (endp == ctx->src || *endp != '-') return -1;
    ctx->src = endp + 1;
    m = strtol(ctx->src, &endp, 10);
    if (endp == ctx->src || *endp != '-') return -1;
    ctx->src = endp + 1;
    d = strtol(ctx->src, &endp, 10);
    if (endp == ctx->src) return -1;
    ctx->src = endp;
    *out_ms = days_from_civil(y, m, d) * 86400000LL;
    return 0;
}

static int lex_tod_part(lex_ctx_t *ctx, int64_t *out_ms)
{
    int64_t h, m;
    double s = 0.0;
    char *endp = NULL;
    h = strtol(ctx->src, &endp, 10);
    if (endp == ctx->src || *endp != ':') return -1;
    ctx->src = endp + 1;
    m = strtol(ctx->src, &endp, 10);
    if (endp == ctx->src) return -1;
    ctx->src = endp;
    if (*ctx->src == ':') {
        ctx->src++;
        s = strtod(ctx->src, &endp);
        if (endp == ctx->src) return -1;
        ctx->src = endp;
    }
    *out_ms = h * 3600000LL + m * 60000LL + (int64_t)(s * 1000.0);
    return 0;
}

static int lex_string(lex_ctx_t *ctx, st_token_t *tok, char quote)
{
    uint32_t n = 0;
    ctx->src++; /* opening quote */
    while (*ctx->src && *ctx->src != quote) {
        char c = *ctx->src;
        if (c == '\n') {
            diag_emit(ctx->diag, DIAG_ERROR, ctx->file, ctx->line,
                      "Unterminated string literal");
            return -1;
        }
        if (c == '$') {
            char e = ctx->src[1];
            ctx->src += 2;
            switch (e) {
            case '$': c = '$'; break;
            case '\'': c = '\''; break;
            case '"': c = '"'; break;
            case 'L': case 'l': c = '\n'; break;
            case 'N': case 'n': c = '\n'; break;
            case 'P': case 'p': c = '\f'; break;
            case 'R': case 'r': c = '\r'; break;
            case 'T': case 't': c = '\t'; break;
            default: {
                /* $hh two hex digits */
                if (isxdigit((unsigned char)e) && isxdigit((unsigned char)ctx->src[0])) {
                    char hex[3] = { e, ctx->src[0], 0 };
                    c = (char)strtol(hex, NULL, 16);
                    ctx->src += 1;
                } else {
                    c = e;
                }
                break;
            }
            }
        } else {
            ctx->src++;
        }
        if (n + 1U < MPLC_ST_TOKEN_TEXT_MAX) {
            tok->text[n++] = c;
        }
    }
    if (*ctx->src != quote) {
        diag_emit(ctx->diag, DIAG_ERROR, ctx->file, ctx->line,
                  "Unterminated string literal");
        return -1;
    }
    ctx->src++;
    tok->text[n] = '\0';
    tok->text_len = n;
    tok->kind = ST_TOK_STRING_LIT;
    return 0;
}

int st_lex(const char *source, const char *filename, st_token_list_t *out,
           diag_ctx_t *diag)
{
    lex_ctx_t ctx;
    st_token_t tok;

    memset(out, 0, sizeof(*out));
    memset(&ctx, 0, sizeof(ctx));
    ctx.src = source;
    ctx.start = source;
    ctx.file = filename;
    ctx.line = 1;
    ctx.diag = diag;

    for (;;) {
        skip_ws(&ctx);
        memset(&tok, 0, sizeof(tok));
        tok.line = ctx.line;

        if (*ctx.src == '\0') {
            tok.kind = ST_TOK_EOF;
            list_push(out, &tok);
            return diag->error_count > 0U ? -1 : 0;
        }

        if (isalpha((unsigned char)*ctx.src) || *ctx.src == '_') {
            uint32_t n = 0;
            const char *start = ctx.src;
            while (ident_char(*ctx.src)) {
                if (n + 1U < MPLC_ST_TOKEN_TEXT_MAX) {
                    tok.text[n++] = *ctx.src;
                }
                ctx.src++;
            }
            tok.text[n] = '\0';
            tok.text_len = n;

            /* Prefixed literals: T#, TIME#, D#, DATE#, TOD#, TIME_OF_DAY#,
             * DT#, DATE_AND_TIME#. Typed numeric literals (INT#5) are
             * handled by the parser using IDENT '#' juxtaposition. */
            if (*ctx.src == '#') {
                if (strcasecmp(tok.text, "T") == 0 || strcasecmp(tok.text, "TIME") == 0 ||
                    strcasecmp(tok.text, "LT") == 0 || strcasecmp(tok.text, "LTIME") == 0) {
                    ctx.src++;
                    if (lex_duration(&ctx, &tok) != 0) return -1;
                    list_push(out, &tok);
                    continue;
                }
                if (strcasecmp(tok.text, "D") == 0 || strcasecmp(tok.text, "DATE") == 0) {
                    int64_t ms = 0;
                    ctx.src++;
                    if (lex_date_part(&ctx, &ms) != 0) {
                        diag_emit(diag, DIAG_ERROR, filename, ctx.line, "Invalid DATE literal");
                        return -1;
                    }
                    tok.kind = ST_TOK_DATE_LIT;
                    tok.i64 = ms;
                    list_push(out, &tok);
                    continue;
                }
                if (strcasecmp(tok.text, "TOD") == 0 ||
                    strcasecmp(tok.text, "TIME_OF_DAY") == 0) {
                    int64_t ms = 0;
                    ctx.src++;
                    if (lex_tod_part(&ctx, &ms) != 0) {
                        diag_emit(diag, DIAG_ERROR, filename, ctx.line, "Invalid TOD literal");
                        return -1;
                    }
                    tok.kind = ST_TOK_TOD_LIT;
                    tok.i64 = ms;
                    list_push(out, &tok);
                    continue;
                }
                if (strcasecmp(tok.text, "DT") == 0 ||
                    strcasecmp(tok.text, "DATE_AND_TIME") == 0) {
                    int64_t dms = 0, tms = 0;
                    ctx.src++;
                    if (lex_date_part(&ctx, &dms) != 0 || *ctx.src != '-') {
                        diag_emit(diag, DIAG_ERROR, filename, ctx.line, "Invalid DT literal");
                        return -1;
                    }
                    ctx.src++;
                    if (lex_tod_part(&ctx, &tms) != 0) {
                        diag_emit(diag, DIAG_ERROR, filename, ctx.line, "Invalid DT literal");
                        return -1;
                    }
                    tok.kind = ST_TOK_DT_LIT;
                    tok.i64 = dms + tms;
                    list_push(out, &tok);
                    continue;
                }
            }
            (void)start;
            tok.kind = ST_TOK_IDENT;
            list_push(out, &tok);
            continue;
        }

        if (isdigit((unsigned char)*ctx.src)) {
            const char *start = ctx.src;
            /* Based literal: 2#0101, 8#777, 16#FF */
            long base = strtol(ctx.src, (char **)&ctx.src, 10);
            if (*ctx.src == '#' && (base == 2 || base == 8 || base == 16)) {
                bool ok;
                ctx.src++;
                tok.i64 = read_based_digits(&ctx, (int)base, &ok);
                if (!ok) {
                    diag_emit(diag, DIAG_ERROR, filename, ctx.line, "Invalid based literal");
                    return -1;
                }
                tok.kind = ST_TOK_INT_LIT;
                list_push(out, &tok);
                continue;
            }
            /* Restart: decimal int or real (underscores allowed) */
            ctx.src = start;
            {
                char buf[64];
                uint32_t n = 0;
                bool is_real = false;
                while (isdigit((unsigned char)*ctx.src) || *ctx.src == '_') {
                    if (*ctx.src != '_' && n + 1U < sizeof(buf)) buf[n++] = *ctx.src;
                    ctx.src++;
                }
                /* '.' followed by digit = real; '..' = range operator */
                if (ctx.src[0] == '.' && isdigit((unsigned char)ctx.src[1])) {
                    is_real = true;
                    if (n + 1U < sizeof(buf)) buf[n++] = *ctx.src;
                    ctx.src++;
                    while (isdigit((unsigned char)*ctx.src) || *ctx.src == '_') {
                        if (*ctx.src != '_' && n + 1U < sizeof(buf)) buf[n++] = *ctx.src;
                        ctx.src++;
                    }
                }
                if (*ctx.src == 'e' || *ctx.src == 'E') {
                    const char *save = ctx.src;
                    char c1 = ctx.src[1];
                    if (isdigit((unsigned char)c1) ||
                        ((c1 == '+' || c1 == '-') && isdigit((unsigned char)ctx.src[2]))) {
                        is_real = true;
                        if (n + 1U < sizeof(buf)) buf[n++] = 'e';
                        ctx.src++;
                        if (*ctx.src == '+' || *ctx.src == '-') {
                            if (n + 1U < sizeof(buf)) buf[n++] = *ctx.src;
                            ctx.src++;
                        }
                        while (isdigit((unsigned char)*ctx.src) || *ctx.src == '_') {
                            if (*ctx.src != '_' && n + 1U < sizeof(buf)) buf[n++] = *ctx.src;
                            ctx.src++;
                        }
                    } else {
                        ctx.src = save;
                    }
                }
                buf[n] = '\0';
                if (is_real) {
                    tok.kind = ST_TOK_REAL_LIT;
                    tok.r64 = strtod(buf, NULL);
                } else {
                    tok.kind = ST_TOK_INT_LIT;
                    tok.i64 = strtoll(buf, NULL, 10);
                }
                list_push(out, &tok);
                continue;
            }
        }

        if (*ctx.src == '\'' || *ctx.src == '"') {
            if (lex_string(&ctx, &tok, *ctx.src) != 0) {
                return -1;
            }
            list_push(out, &tok);
            continue;
        }

        /* Symbols (longest match first) */
        {
            static const char *symbols[] = {
                ":=", "=>", "**", "<>", "<=", ">=", "..",
                "+", "-", "*", "/", "(", ")", "[", "]", ",", ";", ":",
                "<", ">", "=", ".", "%", "#", "&"
            };
            size_t i;
            bool matched = false;
            for (i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
                size_t len = strlen(symbols[i]);
                if (strncmp(ctx.src, symbols[i], len) == 0) {
                    memcpy(tok.text, symbols[i], len);
                    tok.text[len] = '\0';
                    tok.text_len = (uint32_t)len;
                    tok.kind = ST_TOK_SYMBOL;
                    ctx.src += len;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                diag_emit(diag, DIAG_ERROR, filename, ctx.line,
                          "Unexpected character '%c'", *ctx.src);
                ctx.src++;
                continue;
            }
            list_push(out, &tok);
        }
    }
}

void st_token_list_free(st_token_list_t *list)
{
    free(list->toks);
    memset(list, 0, sizeof(*list));
}
