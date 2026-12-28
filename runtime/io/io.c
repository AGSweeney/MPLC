/*
 * Copyright (c) 2026 Adam G. Sweeney <agsweeney@gmail.com>
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "mplc/io.h"
#include "mplc_hal.h"
#include "mplc_endian.h"
#include <string.h>

static void read_channel(const mplc_io_entry_t *entry, uint8_t *data, size_t data_size)
{
    uint16_t index = MPLC_LE16(entry->index);
    uint32_t data_offset = MPLC_LE32(entry->data_offset);

    switch (entry->type) {
    case MPLC_TYPE_BOOL: {
        bool val = false;
        mplc_hal_digital_read(index, &val);
        if (data_offset < data_size) {
            data[data_offset] = val ? 1U : 0U;
        }
        break;
    }
    case MPLC_TYPE_REAL: {
        float val = 0.0f;
        mplc_hal_analog_read(index, &val);
        if (data_size >= sizeof(float) && data_offset <= data_size - sizeof(float)) {
            memcpy(data + data_offset, &val, sizeof(float));
        }
        break;
    }
    case MPLC_TYPE_LREAL: {
        float val = 0.0f;
        double dval;
        mplc_hal_analog_read(index, &val);
        dval = (double)val;
        if (data_size >= sizeof(double) && data_offset <= data_size - sizeof(double)) {
            memcpy(data + data_offset, &dval, sizeof(double));
        }
        break;
    }
    case MPLC_TYPE_INT:
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD: {
        float val = 0.0f;
        int16_t ival;
        mplc_hal_analog_read(index, &val);
        ival = (int16_t)val;
        if (data_size >= sizeof(int16_t) && data_offset <= data_size - sizeof(int16_t)) {
            memcpy(data + data_offset, &ival, sizeof(int16_t));
        }
        break;
    }
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD: {
        float val = 0.0f;
        int32_t ival;
        mplc_hal_analog_read(index, &val);
        ival = (int32_t)val;
        if (data_size >= sizeof(int32_t) && data_offset <= data_size - sizeof(int32_t)) {
            memcpy(data + data_offset, &ival, sizeof(int32_t));
        }
        break;
    }
    default:
        break;
    }
}

static void write_channel(const mplc_io_entry_t *entry, const uint8_t *data, size_t data_size)
{
    uint16_t index = MPLC_LE16(entry->index);
    uint32_t data_offset = MPLC_LE32(entry->data_offset);

    switch (entry->type) {
    case MPLC_TYPE_BOOL: {
        if (data_offset < data_size) {
            bool val = data[data_offset] != 0U;
            mplc_hal_digital_write(index, val);
        }
        break;
    }
    case MPLC_TYPE_REAL: {
        if (data_size >= sizeof(float) && data_offset <= data_size - sizeof(float)) {
            float val = 0.0f;
            memcpy(&val, data + data_offset, sizeof(float));
            mplc_hal_analog_write(index, val);
        }
        break;
    }
    case MPLC_TYPE_LREAL: {
        if (data_size >= sizeof(double) && data_offset <= data_size - sizeof(double)) {
            double val = 0.0;
            memcpy(&val, data + data_offset, sizeof(double));
            mplc_hal_analog_write(index, (float)val);
        }
        break;
    }
    case MPLC_TYPE_INT:
    case MPLC_TYPE_UINT:
    case MPLC_TYPE_WORD: {
        if (data_size >= sizeof(int16_t) && data_offset <= data_size - sizeof(int16_t)) {
            int16_t val = 0;
            memcpy(&val, data + data_offset, sizeof(int16_t));
            mplc_hal_analog_write(index, (float)val);
        }
        break;
    }
    case MPLC_TYPE_DINT:
    case MPLC_TYPE_UDINT:
    case MPLC_TYPE_DWORD: {
        if (data_size >= sizeof(int32_t) && data_offset <= data_size - sizeof(int32_t)) {
            int32_t val = 0;
            memcpy(&val, data + data_offset, sizeof(int32_t));
            mplc_hal_analog_write(index, (float)val);
        }
        break;
    }
    default:
        break;
    }
}

void mplc_io_init(mplc_io_ctx_t *ctx, const mplc_io_entry_t *entries, uint32_t count,
                  uint8_t *data, size_t data_size)
{
    ctx->entries = entries;
    ctx->count = count;
    ctx->data_segment = data;
    ctx->data_size = data_size;
}

void mplc_io_read_inputs(mplc_io_ctx_t *ctx)
{
    uint32_t i;
    if (!ctx || !ctx->entries || !ctx->data_segment) {
        return;
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->entries[i].direction == MPLC_IO_IN) {
            read_channel(&ctx->entries[i], ctx->data_segment, ctx->data_size);
        }
    }
}

void mplc_io_write_outputs(mplc_io_ctx_t *ctx)
{
    uint32_t i;
    if (!ctx || !ctx->entries || !ctx->data_segment) {
        return;
    }
    for (i = 0; i < ctx->count; i++) {
        if (ctx->entries[i].direction == MPLC_IO_OUT) {
            write_channel(&ctx->entries[i], ctx->data_segment, ctx->data_size);
        }
    }
}
