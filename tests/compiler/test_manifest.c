/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

/* The manifest describes the package and never changes it:
 *   test_manifest SOURCE WORKDIR [TEXT...]   every TEXT must be in the manifest */
#include "mplc_compile.h"
#include "mplc/loader.h"
#include "mplc/vm.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failed;
#define CHECK(c) do { if (!(c)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #c); g_failed = 1; } } while (0)

static char *read_all(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    char *b;
    long n;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    b = (char *)malloc((size_t)n + 1U);
    if (b) { *size = fread(b, 1, (size_t)n, f); b[*size] = '\0'; }
    fclose(f);
    return b;
}

int main(int argc, char **argv)
{
    char plain[512], package[512], manifest[512];
    size_t n1 = 0, n2 = 0, n3 = 0;
    char *a, *b, *m, *p;
    mplc_loaded_pkg_t pkg;
    diag_ctx_t d;
    unsigned char *starts;
    uint32_t i, last = 0, ranges = 0;
    int k;

    if (argc < 3) return 2;
    snprintf(plain, sizeof plain, "%s.plain.mplc", argv[2]);
    snprintf(package, sizeof package, "%s.mplc", argv[2]);
    snprintf(manifest, sizeof manifest, "%s.json", argv[2]);
    diag_init(&d);
    CHECK(mplc_compile_file(argv[1], plain, &d) == 0);
    CHECK(mplc_compile_file_with_manifest(argv[1], package, manifest, &d) == 0);
    diag_free(&d);
    a = read_all(plain, &n1); b = read_all(package, &n2); m = read_all(manifest, &n3);
    if (!a || !b || !m) { printf("no output\n"); return 1; }
    CHECK(n1 == n2 && memcmp(a, b, n1) == 0);
    CHECK(mplc_loader_parse((const uint8_t *)b, n2, &pkg) == 0);

    /* Ranges are ordered, inside the code, and cut only between instructions. */
    starts = (unsigned char *)calloc(pkg.code_size + 1U, 1U);
    if (!starts) return 1;
    for (i = 0; i < pkg.code_size;) {
        starts[i] = 1;
        i += 1U + (uint32_t)mplc_vm_operand_size(pkg.code_base[i]);
    }
    starts[pkg.code_size] = 1;
    p = strstr(m, "\"locations\": [");
    CHECK(p != NULL);
    for (p = p ? strchr(p, '[') + 1 : NULL; p && (p = strchr(p, '[')) != NULL; p++) {
        unsigned from = 0, to = 0, line = 0;
        int element = 0;
        CHECK(sscanf(p, "[%u, %u, %u, %d]", &from, &to, &line, &element) == 4);
        CHECK(from >= last && from < to && to <= pkg.code_size && line > 0U);
        if (to <= pkg.code_size) CHECK(starts[from] && starts[to]);
        last = to;
        ranges++;
    }
    CHECK(ranges > 0U);
    for (k = 3; k < argc; k++) {
        if (!strstr(m, argv[k])) { printf("not in the manifest: %s\n", argv[k]); g_failed = 1; }
    }
    free(a); free(b); free(m); free(starts);
    printf("%u ranges\n", (unsigned)ranges);
    return g_failed;
}
