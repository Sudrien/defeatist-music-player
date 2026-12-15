/*
 * miniz.h -- the two calls of it that i18n.c makes, on the system's zlib:
 * raw deflate, all of it in and all of it out at once.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <string.h>
#include <zlib.h>

typedef unsigned char mz_uint8;
typedef struct { z_stream z; } tinfl_decompressor;
typedef enum { TINFL_STATUS_FAILED = -1, TINFL_STATUS_DONE = 0 } tinfl_status;
#define TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF 4

#define tinfl_init(d) memset((d), 0, sizeof *(d))

static inline tinfl_status tinfl_decompress(tinfl_decompressor *d, const mz_uint8 *in, size_t *in_n,
                                            mz_uint8 *start, mz_uint8 *out, size_t *out_n, int flags)
{
    (void)start;
    (void)flags;
    d->z.next_in = (Bytef *)in;
    d->z.avail_in = (uInt)*in_n;
    d->z.next_out = out;
    d->z.avail_out = (uInt)*out_n;
    if (inflateInit2(&d->z, -MAX_WBITS) != Z_OK) return TINFL_STATUS_FAILED;
    const int r = inflate(&d->z, Z_FINISH);
    *in_n = d->z.total_in;
    *out_n = d->z.total_out;
    inflateEnd(&d->z);
    return r == Z_STREAM_END ? TINFL_STATUS_DONE : TINFL_STATUS_FAILED;
}
