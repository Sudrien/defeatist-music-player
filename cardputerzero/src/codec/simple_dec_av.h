/*
 * simple_dec_av.h -- the one thing here that esp_audio_codec has not.
 *
 * A file's Ogg is played to the end of its first stream, as on the Tab5.
 * A station's is a new stream at every song, whose comments are the only
 * place its title is. With `comments` set, Ogg decoders opened by this
 * thread go on into the next stream, and hand over each comment header.
 * NULL: as a file.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Vorbis comments, from the vendor string's length on. */
typedef void (*simple_dec_av_comments_t)(const uint8_t *p, size_t n, void *ctx);
void simple_dec_av_live(simple_dec_av_comments_t comments, void *ctx);

#ifdef __cplusplus
}
#endif
