/*
 * id3chap.h -- 10016: an MP3's chapters, from the CHAP frames of its ID3v2
 * tag, as podcasts have them.
 *
 * Apart from id3tag.c because decoder.c asks for them, and what decodes in
 * cardputerzero/ is built without what reads covers.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "chapters.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The chapters in the tag at the front of `f`, or NULL if it has not two;
 * free() them. Moves the file: the caller puts it back. */
chapters_t *id3_chapters(FILE *f);

/* An ID3 text frame's body, its first byte the encoding, into UTF-8. */
void id3_text_to_utf8(const uint8_t *body, size_t len, char *out, size_t out_len);

#ifdef __cplusplus
}
#endif
