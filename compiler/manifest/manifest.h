/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef MPLC_MANIFEST_H
#define MPLC_MANIFEST_H

#include "codegen/codegen.h"
#include "ir.h"
#include <stddef.h>

/* Names, declaration lines and code locations as JSON (docs/manifest.md).
 * Describes a finished package; the package never depends on it. */
int manifest_write(const char *path, const ir_module_t *mod, const codegen_module_t *cg,
                   const uint8_t *package, size_t package_size);

#endif
