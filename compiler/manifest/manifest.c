/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "manifest/manifest.h"
#include "mplc/loader.h"
#include "mplc_endian.h"
#include <stdio.h>

static const char *type_name(mplc_type_t t)
{
    static const char *const names[] = {
        "BOOL", "SINT", "INT", "DINT", "LINT", "USINT", "UINT", "UDINT", "ULINT",
        "REAL", "LREAL", "BYTE", "WORD", "DWORD", "LWORD", "TIME", "STRING",
        "DATE", "TOD", "DT", "CHAR"
    };
    return (size_t)t < sizeof(names) / sizeof(names[0]) ? names[t] : "";
}

static void put_text(FILE *f, const char *s)
{
    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            fprintf(f, "\\%c", c);
        } else if (c < 0x20U) {
            fprintf(f, "\\u%04x", c);
        } else {
            fputc(c, f);
        }
    }
    fputc('"', f);
}

static const char *separator(uint32_t i)
{
    return i ? ",\n    " : "\n    ";
}

int manifest_write(const char *path, const ir_module_t *mod, const codegen_module_t *cg,
                   const uint8_t *package, size_t package_size)
{
    static const char *const storage[] = { "data", "instance", "block" };
    static const char *const kinds[] = { "program", "function", "functionBlock" };
    mplc_loaded_pkg_t pkg;
    uint32_t p, i, n;
    int failed;
    FILE *f;

    /* Code offsets come from the package itself, not from what was intended. */
    if (mplc_loader_parse(package, package_size, &pkg) != 0 ||
        pkg.pou_count != mod->pou_count || cg->pou_count != mod->pou_count) {
        return -1;
    }
    f = fopen(path, "wb");
    if (!f) return -1;

    fprintf(f, "{\n  \"schema\": \"mplc.manifest\",\n  \"version\": 1,\n"
               "  \"abi\": %u,\n  \"periodUs\": %u,\n  \"dataSize\": %u,\n  \"pous\": [",
            (unsigned)MPLC_LE16(pkg.header->abi_version),
            (unsigned)MPLC_LE32(pkg.header->default_cycle_us),
            (unsigned)MPLC_LE32(pkg.header->data_size));
    for (p = 0; p < mod->pou_count; p++) {
        fprintf(f, "%s{\"id\": %u, \"name\": ", separator(p),
                (unsigned)MPLC_LE16(pkg.pous[p].pou_id));
        put_text(f, mod->pous[p].name);
        fprintf(f, ", \"kind\": \"%s\", \"initializer\": %s, \"codeOffset\": %u, \"codeSize\": %u}",
                kinds[mod->pous[p].kind],
                (mod->pous[p].flags & MPLC_POU_FLAG_INIT) ? "true" : "false",
                (unsigned)MPLC_LE32(pkg.pous[p].code_offset),
                (unsigned)MPLC_LE32(pkg.pous[p].code_size));
    }

    fprintf(f, "\n  ],\n  \"symbols\": [");
    for (i = 0; i < mod->symbol_count; i++) {
        const ir_symbol_t *s = &mod->symbols[i];
        fprintf(f, "%s{\"scope\": ", separator(i));
        put_text(f, s->scope);
        fprintf(f, ", \"name\": ");
        put_text(f, s->name);
        fprintf(f, ", \"type\": ");
        put_text(f, s->scalar ? type_name(s->type) : s->type_name);
        fprintf(f, ", \"scalar\": %s, \"storage\": \"%s\", \"offset\": %u, \"size\": %u",
                s->scalar ? "true" : "false", storage[s->storage],
                (unsigned)s->offset, (unsigned)s->size);
        if (s->bit >= 0) {
            fprintf(f, ", \"bit\": %d", s->bit);
        }
        if (s->direction != MPLC_IO_MEM) {
            fprintf(f, ", \"direction\": \"%s\", \"channel\": %u",
                    s->direction == MPLC_IO_IN ? "input" : "output", (unsigned)s->channel);
        }
        fprintf(f, ", \"line\": %u}", (unsigned)s->line);
    }

    /* id 0: the file gave this element no localId, so it has no lasting identity. */
    fprintf(f, "\n  ],\n  \"elements\": [");
    for (i = 0; i < mod->element_count; i++) {
        const ir_element_t *e = &mod->elements[i];
        fprintf(f, "%s{\"pou\": %u, \"id\": %d, \"kind\": \"%s\", \"name\": ",
                separator(i), (unsigned)e->pou_id, (int)e->loc.element, e->kind);
        put_text(f, e->name);
        fprintf(f, ", \"rung\": %u, \"line\": %u}", (unsigned)e->rung, (unsigned)e->loc.line);
    }

    /* [start, end) in the CODE section, line, element. Gaps are compiler-made code. */
    fprintf(f, "\n  ],\n  \"locations\": [");
    for (p = 0, n = 0; p < cg->pou_count; p++) {
        const codegen_buf_t *b = &cg->pous[p].code;
        const uint32_t base = MPLC_LE32(pkg.pous[p].code_offset);
        for (i = 0; i < b->mark_count; i++) {
            const uint32_t end = i + 1U < b->mark_count ? b->marks[i + 1U].offset : b->size;
            if (b->marks[i].offset >= end || b->marks[i].loc.line == 0U) {
                continue;
            }
            fprintf(f, "%s[%u, %u, %u, %d]", separator(n++), (unsigned)(base + b->marks[i].offset),
                    (unsigned)(base + end), (unsigned)b->marks[i].loc.line,
                    (int)b->marks[i].loc.element);
        }
    }
    fprintf(f, "\n  ]\n}\n");
    failed = ferror(f);
    return fclose(f) != 0 || failed ? -1 : 0;
}
